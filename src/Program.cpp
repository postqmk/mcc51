// Whole-program IR. See Program.h.
#include "Program.h"
#include "AsmText.h"
#include "CodeGen/Prepare.h"
#include "InlineCost.h"
#include "KnownPointers.h"
#include "Intrinsics.h"
#include "Target.h"

#include <llvm/ADT/SetVector.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/Analysis/CallGraph.h>
#include <llvm/Analysis/AliasAnalysis.h>
#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/ScalarEvolution.h>
#include <llvm/Analysis/ScalarEvolutionExpressions.h>
#include <llvm/Analysis/TargetLibraryInfo.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InlineAsm.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/SHA256.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <llvm/Transforms/IPO/Internalize.h>
#include <llvm/Transforms/Scalar/InferAddressSpaces.h>
#include <llvm/Transforms/Scalar/LoopUnrollPass.h>
#include <llvm/Transforms/Scalar/SimpleLoopUnswitch.h>
#include <llvm/Transforms/Utils/Local.h>
#include <llvm/Transforms/Utils/LoopRotationUtils.h>
#include <llvm/Transforms/Utils/LowerMemIntrinsics.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <cctype>

using namespace llvm;

namespace mcc51 {

// Explicit pipeline. Every addition must be measured on the 8051 (PLAN M2).
const char *const kDefaultPipeline =
    "globaldce,"
    "function(lower-expect,sroa<modify-cfg>,early-cse,instcombine<no-verify-fixpoint>,simplifycfg),"
    "mcc51-known-pointers,mcc51-runtime-copies,ipsccp,globalopt,deadargelim,mcc51-specialize-globals,"
    "cgscc(function(mcc51-price-calls),inline,function-attrs,function(sroa<modify-cfg>,early-cse<memssa>,"
    "instcombine<no-verify-fixpoint>,mcc51-infer-address-spaces,simplifycfg,reassociate,"
    "loop-mssa(licm<allowspeculation>),gvn,sccp,dse,adce,simplifycfg,"
    "instcombine<no-verify-fixpoint>)),"
    "mcc51-forget-prices,mcc51-narrow-pointer-args,globalopt,globaldce,constmerge";

// Once, after all inlining. Jump threading copies code, so it runs when it
// can no longer change what gets inlined; sinking moves work to the one
// path that needs it, which also shortens lives across the others.
const char *const kFinalPipeline =
    "mcc51-fixed-frames,mcc51-narrow-pointer-args,"
    "function(mcc51-narrow-loads,jump-threading,correlated-propagation,simplifycfg,sink,"
    "simplifycfg,instcombine<no-verify-fixpoint>,early-cse<memssa>),"
    "globalopt,globaldce,constmerge,"
    "function(loop(mcc51-unswitch-arrays),simplifycfg),"
    "ipsccp<no-func-spec>,globalopt,deadargelim,globaldce,"
    "function(loop(mcc51-peel-control),jump-threading,simplifycfg),"
    // Last, when no pass can fold a case any more: a table hides its values.
    "function(simplifycfg<switch-to-lookup>)";

std::string where(const Instruction &I) {
    if (const DebugLoc &DL = I.getDebugLoc()) {
        auto *loc = DL.get();
        std::string file = loc->getFilename().str();
        return file + ":" + std::to_string(loc->getLine()) + ":" + std::to_string(loc->getColumn());
    }
    return "in function " + I.getFunction()->getName().str();
}

std::string where(const GlobalValue &GV) {
    if (auto *F = dyn_cast<Function>(&GV))
        if (auto *SP = F->getSubprogram())
            return SP->getFilename().str() + ":" + std::to_string(SP->getLine());
    if (auto *GO = dyn_cast<GlobalObject>(&GV)) {
        std::string u = unitOf(*GO);
        if (!u.empty()) return u + ": '" + GV.getName().str() + "'";
    }
    return GV.getName().str();
}

std::string unitOf(const GlobalObject &GO) {
    if (auto *md = GO.getMetadata(kMDUnit))
        if (auto *s = dyn_cast<MDString>(md->getOperand(0))) return s->getString().str();
    return "";
}

void Program::error(const std::string &loc, const std::string &msg) {
    if (!reported_.insert(loc + "\n" + msg).second) return;
    errs() << loc << ": error: " << msg << "\n";
    ++errors_;
}

namespace {

// Strip pointer casts in annotation entries down to the annotated global.
GlobalValue *annotatedValue(Constant *C) {
    return dyn_cast<GlobalValue>(C->stripPointerCasts());
}

std::string stringOf(Constant *C) {
    auto *GV = dyn_cast<GlobalVariable>(C->stripPointerCasts());
    if (!GV || !GV->hasInitializer()) return "";
    if (auto *CDA = dyn_cast<ConstantDataArray>(GV->getInitializer()))
        if (CDA->isCString()) return CDA->getAsCString().str();
    return "";
}

// The first annotation argument as an integer, if present.
std::optional<int64_t> annotationArg(Constant *C) {
    auto *GV = dyn_cast<GlobalVariable>(C->stripPointerCasts());
    if (!GV || !GV->hasInitializer()) return std::nullopt;
    Constant *init = GV->getInitializer();
    if (init->isNullValue()) return 0;
    auto *S = dyn_cast<ConstantStruct>(init);
    if (!S || S->getNumOperands() < 1) return std::nullopt;
    // Annotation arguments are C ints: read addresses like 0xff80 unsigned.
    if (auto *CI = dyn_cast<ConstantInt>(S->getOperand(0))) return CI->getZExtValue();
    return std::nullopt;
}

// Identifiers in inline asm text that can name C symbols (_name).
void asmSymbols(StringRef text, StringSet<> &out) {
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c == '_' && (i == 0 || !(std::isalnum((unsigned char)text[i - 1]) || text[i - 1] == '_' ||
                                     text[i - 1] == '$'))) {
            size_t j = i + 1;
            while (j < text.size() && (std::isalnum((unsigned char)text[j]) || text[j] == '_')) ++j;
            if (j > i + 1) out.insert(text.substr(i + 1, j - i - 1));
            i = j;
        }
    }
}

// Mark the objects and functions that inline asm in M names: they must
// survive and keep their storage. Returns those not marked before. Names
// of static ones only count inside their own unit.
std::vector<GlobalValue *> markAsmRefs(Module &M, bool oneUnit) {
    StringSet<> names;
    std::vector<std::string> texts;
    for (Function &F : M)
        for (Instruction &I : instructions(F))
            if (auto *CB = dyn_cast<CallBase>(&I))
                if (auto *IA = dyn_cast<InlineAsm>(CB->getCalledOperand())) {
                    texts.push_back(IA->getAsmString().str());
                    asmSymbols(texts.back(), names);
                }
    std::vector<GlobalValue *> marked;
    for (auto &entry : names) {
        StringRef name = entry.getKey();
        auto *GO = dyn_cast_or_null<GlobalObject>(M.getNamedValue(name));
        if (!GO) continue; // an equate, register or label
        if (!oneUnit && GO->hasLocalLinkage()) continue;
        if (GO->getMetadata(kMDAt)) continue; // emitted as an equate
        bool fresh;
        if (auto *F = dyn_cast<Function>(GO)) {
            fresh = !F->hasFnAttribute(kAttrAsmRef);
            F->addFnAttr(kAttrAsmRef);
            std::string symbol = ("_" + name).str();
            if (any_of(texts, [&](const std::string &t) { return asmUse(t, symbol).address; })) F->addFnAttr(kAttrAsmAddr);
        } else {
            fresh = !GO->getMetadata(kAttrAsmRef);
            GO->setMetadata(kAttrAsmRef, MDNode::get(M.getContext(), {}));
        }
        if (fresh) marked.push_back(GO);
    }
    return marked;
}

MDNode *mdString(LLVMContext &ctx, StringRef s) { return MDNode::get(ctx, MDString::get(ctx, s)); }

MDNode *mdInt(LLVMContext &ctx, uint32_t v) {
    return MDNode::get(ctx, ConstantAsMetadata::get(ConstantInt::get(Type::getInt32Ty(ctx), v)));
}

} // namespace

bool Program::normalizeUnit(Module &M, const std::string &unit, unsigned index) {
    unsigned before = errors_;
    LLVMContext &ctx = M.getContext();

    // Record the owning unit on every definition.
    for (GlobalObject &GO : M.global_objects())
        if (!GO.isDeclaration()) GO.setMetadata(kMDUnit, mdString(ctx, unit));

    // Decode SDCC keyword annotations.
    std::vector<std::pair<GlobalVariable *, uint32_t>> absolute;
    if (GlobalVariable *ann = M.getNamedGlobal("llvm.global.annotations")) {
        if (auto *arr = dyn_cast<ConstantArray>(ann->getInitializer())) {
            for (Use &U : arr->operands()) {
                auto *entry = cast<ConstantStruct>(U.get());
                GlobalValue *GV = annotatedValue(entry->getOperand(0));
                std::string kind = stringOf(entry->getOperand(1));
                std::string file = stringOf(entry->getOperand(2));
                uint64_t line = cast<ConstantInt>(entry->getOperand(3))->getZExtValue();
                std::string loc = file + ":" + std::to_string(line);
                auto arg = annotationArg(entry->getOperand(4));
                if (!GV || kind.rfind("mcc51.", 0) != 0) continue;
                auto *F = dyn_cast<Function>(GV);
                auto *V = dyn_cast<GlobalVariable>(GV);
                if (kind == "mcc51.at" && V && arg) {
                    if (*arg < 0 || *arg > 0xffff) {
                        error(loc, "__at address out of range");
                        continue;
                    }
                    absolute.push_back({V, uint32_t(*arg)});
                } else if (kind == "mcc51.interrupt" && F && arg) {
                    if (*arg < 0 || *arg > 31) error(loc, "interrupt number out of range");
                    F->addFnAttr(kAttrInterrupt, std::to_string(*arg));
                } else if (kind == "mcc51.using" && F && arg) {
                    if (*arg < 0 || *arg > 3) error(loc, "register bank out of range");
                    F->addFnAttr(kAttrUsing, std::to_string(*arg));
                } else if (kind == "mcc51.critical" && F) {
                    // The backend wraps the function in its critical section,
                    // so the body must stay a function of its own.
                    F->addFnAttr(kAttrCritical);
                    F->removeFnAttr(Attribute::AlwaysInline);
                    F->addFnAttr(Attribute::NoInline);
                } else if (kind == "mcc51.unsupported.banked") {
                    error(loc, "__banked functions are not supported");
                } else {
                    error(loc, "malformed " + kind + " annotation");
                }
            }
        }
        ann->eraseFromParent();
    }
    // Annotation strings and argument structs are now unused.
    for (GlobalVariable &GV : make_early_inc_range(M.globals()))
        if (GV.getSection() == "llvm.metadata" && GV.use_empty()) GV.eraseFromParent();

    // Absolute objects carry their address and no storage. External ones keep
    // their name so declarations in several units merge. Unit-local ones are
    // renamed apart. Initialized absolute objects are not supported yet.
    std::vector<Metadata *> unitAbs;
    for (auto [V, addr] : absolute) {
        unsigned as = V->getAddressSpace();
        std::string cname = V->getName().str();
        std::string loc = unit + ": '" + cname + "'";
        if (as == AS_GENERIC || as == AS_PROGRAM) {
            error(loc, "__at needs a memory space qualifier");
            continue;
        }
        if (V->hasInitializer() && !V->getInitializer()->isNullValue()) {
            error(loc, "initialized __at objects are not supported");
            continue;
        }
        unitAbs.push_back(MDNode::get(ctx, {MDString::get(ctx, cname),
                                            ConstantAsMetadata::get(ConstantInt::get(Type::getInt32Ty(ctx), as)),
                                            ConstantAsMetadata::get(ConstantInt::get(Type::getInt32Ty(ctx), addr))}));
        std::string key = V->hasLocalLinkage() ? cname + ".abs" + std::to_string(index) : cname;
        auto [it, fresh] = absolute_.try_emplace(key, Abs{as, addr, loc});
        if (!fresh && (it->second.as != as || it->second.addr != addr)) {
            error(loc, "conflicting __at placement, previously " + it->second.loc);
            continue;
        }
        V->setInitializer(nullptr);
        V->setLinkage(GlobalValue::ExternalLinkage);
        V->setMetadata(kMDUnit, nullptr);
        V->setMetadata(kMDAt, mdInt(ctx, addr));
        V->setMetadata(kMDCName, mdString(ctx, cname));
        V->setName(key);
    }

    std::vector<GlobalValue *> named = markAsmRefs(M, true);
    std::vector<Metadata *> unitRefs;
    for (GlobalValue *GV : named) unitRefs.push_back(MDString::get(ctx, GV->getName()));
    if (!named.empty()) appendToCompilerUsed(M, named);

    NamedMDNode *units = M.getOrInsertNamedMetadata(kMDUnits);
    units->addOperand(MDNode::get(ctx, {MDString::get(ctx, unit), MDNode::get(ctx, unitAbs),
                                        MDNode::get(ctx, unitRefs)}));

    // __critical cleanups pass the saved flag by address. Pass the value so
    // SROA can keep it in a register.
    if (Function *exitFn = M.getFunction(kCriticalExit)) {
        FunctionCallee restore = M.getOrInsertFunction(
            kCriticalRestore, FunctionType::get(Type::getVoidTy(ctx), {Type::getInt8Ty(ctx)}, false));
        for (User *U : make_early_inc_range(exitFn->users())) {
            auto *CI = dyn_cast<CallInst>(U);
            if (!CI || CI->getCalledFunction() != exitFn) continue;
            IRBuilder<> B(CI);
            Value *saved = B.CreateLoad(B.getInt8Ty(), CI->getArgOperand(0), true);
            CallInst *R = B.CreateCall(restore, {saved});
            R->setDebugLoc(CI->getDebugLoc());
            CI->eraseFromParent();
        }
        if (exitFn->use_empty()) exitFn->eraseFromParent();
    }
    return errors_ == before;
}

// Every module must come from mcc51 -c: the dialect adapter and frontend
// checks are part of the language contract, so foreign bitcode is refused.
std::unique_ptr<Module> Program::parse(const std::string &path, UnitRecord *record) {
    auto buf = MemoryBuffer::getFile(path);
    if (!buf) {
        error(path, "cannot read: " + buf.getError().message());
        return nullptr;
    }
    auto mod = parseBitcodeFile((*buf)->getMemBufferRef(), ctx_);
    if (!mod) {
        error(path, "invalid bitcode: " + toString(mod.takeError()));
        return nullptr;
    }
    NamedMDNode *fe = (*mod)->getNamedMetadata(kMDFrontend);
    MDNode *stamp = fe && fe->getNumOperands() == 1 ? fe->getOperand(0) : nullptr;
    if (!stamp || stamp->getNumOperands() != 2 || !isa<MDString>(stamp->getOperand(0)) ||
        !isa<MDString>(stamp->getOperand(1))) {
        error(path, "not compiled by mcc51 -c");
        return nullptr;
    }
    if (record) {
        record->bitcode = path;
        record->frontend = cast<MDString>(stamp->getOperand(0))->getString().str();
        record->source = cast<MDString>(stamp->getOperand(1))->getString().str();
        if (NamedMDNode *ident = (*mod)->getNamedMetadata("llvm.ident"))
            if (ident->getNumOperands() && ident->getOperand(0)->getNumOperands())
                if (auto *s = dyn_cast<MDString>(ident->getOperand(0)->getOperand(0)))
                    record->producer = s->getString().str();
        record->sha256 = toHex(SHA256::hash(arrayRefFromStringRef((*buf)->getBuffer())), true);
    }
    // One stamp per unit; the linked program records units separately.
    (*mod)->eraseNamedMetadata(fe);
    return std::move(*mod);
}

bool Program::load(const ProgramOptions &opts) {
    module_ = std::make_unique<Module>("mcc51.program", ctx_);
    Linker linker(*module_);
    unsigned index = 0;
    for (const std::string &path : opts.inputs) {
        UnitRecord record;
        auto mod = parse(path, &record);
        if (!mod) continue;
        units_.push_back(record);
        std::string unit = path;
        if (StringRef(unit).ends_with(".bc")) unit.resize(unit.size() - 3);
        if (!normalizeUnit(*mod, unit, index++)) continue;
        if (module_->getDataLayout().isDefault()) {
            module_->setDataLayout(mod->getDataLayout());
            module_->setTargetTriple(mod->getTargetTriple());
        }
        if (linker.linkInModule(std::move(mod))) error(path, "link failed");
    }
    if (errors_) return false;

    // The linker keeps the first declaration it meets, metadata included, and
    // only the defining unit's carries the address: put it back on
    // declarations that came from a plain extern in another unit.
    for (auto &[key, abs] : absolute_) {
        GlobalVariable *GV = module_->getNamedGlobal(key);
        if (!GV || GV->getMetadata(kMDAt)) continue;
        if (GV->getAddressSpace() != abs.as) {
            error(abs.loc, "declared in another memory space elsewhere");
            continue;
        }
        GV->setMetadata(kMDAt, mdInt(ctx_, abs.addr));
        GV->setMetadata(kMDCName, mdString(ctx_, key));
    }
    if (errors_) return false;

    // SDCC calls this before its own static initialization. mcc51's startup
    // already zeroes and initializes static storage, so a program that
    // defines it for that purpose loses nothing. Anything else it does would
    // be lost silently, so say so.
    for (const char *name : {"__sdcc_external_startup", "_sdcc_external_startup"})
        if (Function *hook = module_->getFunction(name); hook && !hook->isDeclaration())
            errs() << where(*hook) << ": warning: '" << name
                   << "' is SDCC's startup hook and is never called. mcc51's startup clears and "
                      "initializes static storage before main\n";

    runtimeDir_ = opts.runtimeDir;
    keepFunctions_ = opts.keepFunctions;
    verbose_ = opts.verbose;
    // One appendToCompilerUsed call: each call leaves the previous array
    // holding the same addrspacecast, which then looks like a real use.
    // A definition replaces a marked declaration from another unit, so mark
    // the program again.
    std::vector<GlobalValue *> kept = markAsmRefs(*module_, false);
    auto named = [](const Function &F, const std::string &name) {
        StringRef n = F.getName();
        return !F.isDeclaration() &&
               (n == name || (n.starts_with(name + ".") &&
                              n.drop_front(name.size() + 1).find_first_not_of("0123456789") == StringRef::npos));
    };
    for (const std::string &name : keepFunctions_) {
        bool found = false;
        for (Function &F : *module_) {
            if (!named(F, name)) continue;
            F.addFnAttr(Attribute::NoInline);
            F.addFnAttr(kAttrKeep);
            kept.push_back(&F);
            found = true;
        }
        // Probe lists are shared between builds; a function one build lacks is fine.
        if (!found && opts.verbose) errs() << "mcc51: --keep-function " << name << ": not in this program\n";
    }
    for (const std::string &name : opts.inlineFunctions) {
        bool found = false;
        for (Function &F : *module_) {
            if (!named(F, name)) continue;
            found = true;
            if (F.hasFnAttribute(kAttrKeep)) continue; // --keep-function wins
            if (F.hasFnAttribute(Attribute::NoInline) || F.hasFnAttribute(Attribute::Naked)) {
                errs() << where(F) << ": warning: --inline-function " << name << ": '" << F.getName()
                       << "' is " << (F.hasFnAttribute(Attribute::Naked) ? "naked" : "noinline")
                       << " and stays out of line\n";
                continue;
            }
            F.addFnAttr(Attribute::AlwaysInline);
        }
        if (!found && opts.verbose) errs() << "mcc51: --inline-function " << name << ": not in this program\n";
    }
    if (!kept.empty()) appendToCompilerUsed(*module_, kept);
    runtimeUnitDir_ = commonDirectory(opts.inputs) + "/mcc51rt/";
    nextUnit_ = index;
    linkRuntime();
    sources_.collect(*module_);
    return errors_ == 0;
}

// Pull in the runtime modules that define a needed symbol, and what they
// need in turn. Link each once so their statics are not duplicated. Their
// definitions are weak so a program can supply its own.
bool Program::linkRuntime() {
    std::map<std::string, std::unique_ptr<Module>> runtime;
    std::map<std::string, UnitRecord> records;
    std::error_code ec;
    for (sys::fs::directory_iterator it(runtimeDir_, ec), end; it != end && !ec; it.increment(ec))
        if (StringRef(it->path()).ends_with(".bc") && !linkedRuntime_.count(it->path()))
            if (auto mod = parse(it->path(), &records[it->path()])) runtime[it->path()] = std::move(mod);
    auto undefinedIn = [](Module &M, StringSet<> &out) {
        for (Function &F : M)
            if (F.isDeclaration() && !F.isIntrinsic() && !F.use_empty()) out.insert(F.getName());
        for (GlobalVariable &GV : M.globals())
            if (GV.isDeclaration() && !GV.use_empty() && !GV.getMetadata(kMDAt)) out.insert(GV.getName());
    };
    StringSet<> wanted;
    undefinedIn(*module_, wanted);
    std::vector<std::string> chosen;
    for (bool changed = true; changed;) {
        changed = false;
        for (auto &[path, mod] : runtime) {
            if (std::find(chosen.begin(), chosen.end(), path) != chosen.end()) continue;
            bool provides = false;
            for (GlobalValue &GV : mod->global_values())
                if (!GV.isDeclaration() && !GV.hasLocalLinkage() && wanted.contains(GV.getName())) provides = true;
            if (!provides) continue;
            chosen.push_back(path);
            undefinedIn(*mod, wanted);
            changed = true;
        }
    }
    Linker linker(*module_);
    for (const std::string &path : chosen) {
        auto mod = std::move(runtime[path]);
        for (GlobalValue &GV : mod->global_values())
            if (!GV.isDeclaration() && GV.hasExternalLinkage()) {
                GV.setLinkage(GlobalValue::WeakAnyLinkage);
                // A program's own definition replaces this one, and the mark.
                if (auto *F = dyn_cast<Function>(&GV)) F->addFnAttr(kRuntimeAttr);
            }
        std::string unit = runtimeUnitDir_ + sys::path::stem(path).str();
        linkedRuntime_.insert(path);
        records[path].runtime = true;
        units_.push_back(records[path]);
        if (!normalizeUnit(*mod, unit, nextUnit_++)) continue;
        if (linker.linkInModule(std::move(mod))) error(path, "link failed");
    }
    return !chosen.empty();
}

// Replace operations the backend leaves to the runtime with calls:
// division and remainder (except those that fit DIV AB, see
// narrowDivision) and multiplication wider than 16 bits.
bool isSparseFactor(const Value *V) {
    auto *CI = dyn_cast<ConstantInt>(V);
    if (!CI) return false;
    // Whole bytes are moved, not shifted.
    unsigned steps = 0, last = 0, terms = 0;
    for (unsigned b = 0; b < CI->getBitWidth(); ++b)
        if (CI->getValue()[b]) {
            steps += (b - last) % 8 + (terms++ ? 1 : 0);
            last = b;
        }
    return steps <= kSparseFactorSteps;
}

// A division or remainder whose operands fit in 8 bits, as one DIV AB:
// unsigned operands directly, signed ones on their magnitudes, which are
// at most 128, with the sign put back. Null if the operands may not fit.
static Value *narrowDivision(BinaryOperator *BO) {
    const DataLayout &DL = BO->getModule()->getDataLayout();
    Type *T = BO->getType();
    unsigned w = T->getIntegerBitWidth();
    bool rem = BO->getOpcode() == Instruction::URem || BO->getOpcode() == Instruction::SRem;
    bool isSigned = BO->getOpcode() == Instruction::SDiv || BO->getOpcode() == Instruction::SRem;
    Value *x = BO->getOperand(0), *y = BO->getOperand(1);
    auto fitsUnsigned = [&](Value *v) { return computeKnownBits(v, DL, nullptr, BO).countMinLeadingZeros() >= w - 8; };
    auto fitsSigned = [&](Value *v) { return ComputeNumSignBits(v, DL, nullptr, BO) >= w - 7; };
    IRBuilder<> B(BO);
    Type *I8 = B.getInt8Ty();
    auto divide = [&](Value *a, Value *b) { return rem ? B.CreateURem(a, b) : B.CreateUDiv(a, b); };
    if (w > 8 && fitsUnsigned(x) && fitsUnsigned(y))
        return B.CreateZExt(divide(B.CreateTrunc(x, I8), B.CreateTrunc(y, I8)), T);
    if (!isSigned || !fitsSigned(x) || !fitsSigned(y)) return nullptr;
    Value *x8 = B.CreateSExtOrTrunc(x, I8), *y8 = B.CreateSExtOrTrunc(y, I8);
    Value *zero = ConstantInt::get(I8, 0);
    Value *xn = B.CreateICmpSLT(x8, zero), *yn = B.CreateICmpSLT(y8, zero);
    Value *ax = B.CreateSelect(xn, B.CreateNeg(x8), x8), *ay = B.CreateSelect(yn, B.CreateNeg(y8), y8);
    Value *r = B.CreateZExtOrTrunc(divide(ax, ay), T);
    // The quotient is negative when the signs differ, the remainder when
    // the dividend is.
    return B.CreateSelect(rem ? xn : B.CreateXor(xn, yn), B.CreateNeg(r), r);
}

bool Program::lowerOps() {
    Module &M = *module_;
    bool lowered = false;
    for (Function &F : M) {
        lowered |= expandMulOverflow(F);
        for (Instruction &I : make_early_inc_range(instructions(F))) {
            auto *BO = dyn_cast<BinaryOperator>(&I);
            if (!BO || !BO->getType()->isIntegerTy()) continue;
            unsigned w = BO->getType()->getIntegerBitWidth();
            const char *op = nullptr;
            bool isSigned = false;
            switch (BO->getOpcode()) {
            case Instruction::UDiv: op = "udiv"; break;
            case Instruction::URem: op = "urem"; break;
            case Instruction::SDiv: op = "sdiv"; isSigned = true; break;
            case Instruction::SRem: op = "srem"; isSigned = true; break;
            case Instruction::Mul:
                // The selector expands sparse constant factors into shifts and adds.
                op = w > 16 && !isSparseFactor(BO->getOperand(0)) && !isSparseFactor(BO->getOperand(1)) ? "mul"
                                                                                                       : nullptr;
                break;
            default: break;
            }
            if (!op || (w <= 8 && !isSigned && BO->getOpcode() != Instruction::Mul)) continue;
            if (BO->getOpcode() != Instruction::Mul)
                if (Value *n = narrowDivision(BO)) {
                    n->takeName(BO);
                    BO->replaceAllUsesWith(n);
                    BO->eraseFromParent();
                    continue;
                }
            // Wider products were expanded into 32-bit ones before.
            bool mul = BO->getOpcode() == Instruction::Mul;
            unsigned n = w <= 8 ? 8 : w <= 16 ? 16 : w <= 32 ? 32 : w <= 64 && !mul ? 64 : 0;
            if (!n) {
                error(where(*BO), std::to_string(w) + "-bit " + op + " is not supported");
                continue;
            }
            IRBuilder<> B(BO);
            Type *T = B.getIntNTy(n);
            auto ext = [&](Value *v) { return isSigned ? B.CreateSExt(v, T) : B.CreateZExt(v, T); };
            FunctionCallee fn = M.getOrInsertFunction(std::string("__mcc51_") + op + std::to_string(n),
                                                      FunctionType::get(T, {T, T}, false));
            CallInst *call = B.CreateCall(fn, {ext(BO->getOperand(0)), ext(BO->getOperand(1))});
            // Hoisting drops an instruction's position, but the verifier
            // wants one on calls in functions with debug info.
            DebugLoc loc = BO->getDebugLoc();
            if (DISubprogram *SP = F.getSubprogram(); SP && !loc) loc = DILocation::get(F.getContext(), 0, 0, SP);
            call->setDebugLoc(loc);
            BO->replaceAllUsesWith(B.CreateTrunc(call, BO->getType()));
            BO->eraseFromParent();
            lowered = true;
        }
    }
    return lowered;
}

bool Program::lowerLibcalls(const std::string &pipeline) {
    if (!lowerOps()) return errors_ == 0;
    // Not every lowered operation needs a helper that is not linked yet.
    linkRuntime();
    for (Function &F : *module_)
        if (F.isDeclaration() && !F.use_empty() && F.getName().starts_with("__mcc51_") &&
            F.getName() != kCriticalEnter && F.getName() != kCriticalRestore)
            error("mcc51", "runtime helper '" + F.getName().str() + "' is missing from " + runtimeDir_);
    if (errors_) return false;
    // Keep the helpers external while optimizing so their arguments are not
    // propagated into them: a constant operand would let instcombine form
    // the very operation the helper implements.
    internalize(true);
    if (!optimize(pipeline)) return false;
    // Optimization may have formed new operations; lower those without
    // optimizing again.
    if (lowerOps()) linkRuntime();
    internalize(false);
    return errors_ == 0;
}

std::string commonDirectory(const std::vector<std::string> &paths) {
    if (paths.empty()) return ".";
    std::string common = sys::path::parent_path(paths.front()).str();
    for (const std::string &p : paths) {
        while (!common.empty() && !(StringRef(p).starts_with(common + "/"))) common = sys::path::parent_path(common).str();
    }
    return common.empty() ? "." : common;
}

void Program::internalize(bool keepHelpers) {
    Module &M = *module_;
    // Roots: main, interrupt vectors and anything named from inline asm.
    StringSet<> keep;
    keep.insert("main");
    if (keepHelpers)
        for (Function &F : M)
            if (F.getName().starts_with("__mcc51_") && !F.isDeclaration()) keep.insert(F.getName());
    for (Function &F : M)
        if (F.hasFnAttribute(kAttrInterrupt) || F.hasFnAttribute(kAttrAsmRef) || F.hasFnAttribute(kAttrKeep))
            keep.insert(F.getName());
    for (GlobalVariable &GV : M.globals())
        if (GV.getMetadata(kAttrAsmRef)) keep.insert(GV.getName());
    internalizeModule(M, [&](const GlobalValue &GV) {
        return keep.contains(GV.getName()) || GV.isDeclaration() || GV.getName().starts_with("llvm.");
    });
    // Roots stay alive through llvm.compiler.used; mark them so after DCE.
    ModuleAnalysisManager MAM;
    PassBuilder PB;
    PB.registerModuleAnalyses(MAM);
    GlobalDCEPass().run(M, MAM);
}

void Program::prepare() {}

namespace {

// Give every defined generic (AS0) object the space the backend places it
// in: CODE when constant, XDATA otherwise. Uses see an addrspacecast to
// the generic space, so pointer values are unchanged. Inference then
// carries the specific space to the loads and stores that can use it.
struct SpecializeGlobalsPass : PassInfoMixin<SpecializeGlobalsPass> {
    PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
        std::vector<GlobalVariable *> work;
        for (GlobalVariable &GV : M.globals())
            if (GV.getAddressSpace() == AS_GENERIC && !GV.isDeclaration() && !GV.getName().starts_with("llvm.") &&
                !GV.hasSection() && !GV.getMetadata(kMDAt))
                work.push_back(&GV);
        for (GlobalVariable *GV : work) {
            unsigned as = GV->isConstant() ? AS_CODE : AS_XDATA;
            auto *NG = new GlobalVariable(M, GV->getValueType(), GV->isConstant(), GV->getLinkage(),
                                          GV->getInitializer(), "", GV, GV->getThreadLocalMode(), as);
            NG->copyAttributesFrom(GV);
            NG->copyMetadata(GV, 0);
            GV->replaceAllUsesWith(ConstantExpr::getAddrSpaceCast(NG, GV->getType()));
            NG->takeName(GV);
            GV->eraseFromParent();
        }
        return work.empty() ? PreservedAnalyses::all() : PreservedAnalyses::none();
    }
};

// The space a generic pointer argument or result is known to come from.
constexpr int kAnySpace = -1, kNoSpace = -2;

// Whether the backend expands a memory intrinsic as a counted loop: a
// constant length into XDATA, from XDATA or CODE (see Selector::copyLoop).
bool countedLoop(const MemIntrinsic &MI) {
    auto *len = dyn_cast<ConstantInt>(MI.getLength());
    if (!len || len->getZExtValue() > 0xffff || MI.getDestAddressSpace() != AS_XDATA) return false;
    if (isa<MemSetInst>(MI)) return true;
    if (auto *MC = dyn_cast<MemCpyInst>(&MI))
        return MC->getSourceAddressSpace() == AS_XDATA || MC->getSourceAddressSpace() == AS_CODE;
    return false;
}

// Bytes of a constant-length intrinsic, or none.
std::optional<uint64_t> constantLength(const MemIntrinsic &MI) {
    if (auto *len = dyn_cast<ConstantInt>(MI.getLength())) return len->getZExtValue();
    return std::nullopt;
}

// The space the object behind a pointer has or will have: generic objects
// are placed in CODE when constant and XDATA otherwise, as below.
int objectSpace(const Value *V) {
    const Value *O = getUnderlyingObject(V);
    if (auto *GV = dyn_cast<GlobalVariable>(O)) {
        unsigned as = GV->getAddressSpace();
        if (as == AS_XDATA || as == AS_CODE) return int(as);
        if (as == AS_GENERIC && !GV->isDeclaration() && !GV->getName().starts_with("llvm.") && !GV->hasSection() &&
            !GV->getMetadata(kMDAt))
            return GV->isConstant() ? AS_CODE : AS_XDATA;
    }
    return kNoSpace;
}

// A loop that copies or fills more than 8 elements, one store per
// iteration through a pointer that steps by the element size, of a value
// that is invariant or loaded the same way from memory the store cannot
// reach; and tests its exit at the top.
bool copyLoopCandidate(Loop *L, ScalarEvolution &SE, AAResults &AA) {
    BasicBlock *H = L->getHeader(), *latch = L->getLoopLatch();
    if (!L->isInnermost() || L->getNumBlocks() != 2 || !latch || latch == H || !L->isLoopExiting(H) ||
        L->isLoopExiting(latch) || SE.getSmallConstantTripCount(L) <= 8)
        return false;
    StoreInst *store = nullptr;
    for (BasicBlock *BB : L->blocks())
        for (Instruction &I : *BB) {
            if (auto *S = dyn_cast<StoreInst>(&I)) {
                if (store || !S->isSimple()) return false;
                store = S;
            } else if (I.mayHaveSideEffects() || (I.mayReadFromMemory() && !isa<LoadInst>(I))) {
                return false;
            }
        }
    if (!store || store->getParent() != latch) return false;
    const DataLayout &DL = H->getDataLayout();
    auto strided = [&](Value *P, Type *T) {
        auto *AR = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(P));
        if (!AR || AR->getLoop() != L || !AR->isAffine()) return false;
        auto *step = dyn_cast<SCEVConstant>(AR->getStepRecurrence(SE));
        return step && step->getAPInt() == DL.getTypeStoreSize(T).getFixedValue();
    };
    Value *V = store->getValueOperand();
    if (!strided(store->getPointerOperand(), V->getType())) return false;
    if (L->isLoopInvariant(V)) return true;
    auto *load = dyn_cast<LoadInst>(V);
    // Overlapping copies would become memmove, which has no counted loop.
    return load && load->isSimple() && L->contains(load) && strided(load->getPointerOperand(), load->getType()) &&
           AA.isNoAlias(MemoryLocation::getBeforeOrAfter(load->getPointerOperand()),
                        MemoryLocation::getBeforeOrAfter(store->getPointerOperand()));
}

// Rotates the copy loop candidates, so that loop idiom recognition sees
// their store run on every iteration. Other loops keep their form.
struct RotateCopyLoopsPass : PassInfoMixin<RotateCopyLoopsPass> {
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &FAM) {
        auto &LI = FAM.getResult<LoopAnalysis>(F);
        auto &SE = FAM.getResult<ScalarEvolutionAnalysis>(F);
        auto &DT = FAM.getResult<DominatorTreeAnalysis>(F);
        auto &AC = FAM.getResult<AssumptionAnalysis>(F);
        auto &TTI = FAM.getResult<TargetIRAnalysis>(F);
        auto &AA = FAM.getResult<AAManager>(F);
        SimplifyQuery SQ(F.getDataLayout(), &DT, &AC);
        bool changed = false;
        for (Loop *L : LI.getLoopsInPreorder())
            if (copyLoopCandidate(L, SE, AA))
                changed |= LoopRotation(L, &LI, &TTI, &AC, &DT, &SE, nullptr, SQ, false, unsigned(-1), false);
        if (!changed) return PreservedAnalyses::all();
        PreservedAnalyses PA;
        PA.preserve<LoopAnalysis>();
        PA.preserve<DominatorTreeAnalysis>();
        return PA;
    }
};

// Moves the test of a loop to its end when the count is known and not zero,
// so that a round takes one jump instead of two. The pipelines leave loops
// alone because rotation copies the test, which costs flash. Here the copy
// is known to pass and disappears, so only headers that hold nothing but the
// test are taken. A counter that steps by one is then compared for equality
// with its last value: one cjne, where an order needs a subtraction.
struct RotateCountedLoopsPass : PassInfoMixin<RotateCountedLoopsPass> {
    PreservedAnalyses run(Function &F, FunctionAnalysisManager &FAM) {
        auto &LI = FAM.getResult<LoopAnalysis>(F);
        auto &SE = FAM.getResult<ScalarEvolutionAnalysis>(F);
        auto &DT = FAM.getResult<DominatorTreeAnalysis>(F);
        auto &AC = FAM.getResult<AssumptionAnalysis>(F);
        auto &TTI = FAM.getResult<TargetIRAnalysis>(F);
        SimplifyQuery SQ(F.getDataLayout(), &DT, &AC);
        bool changed = false;
        for (Loop *L : LI.getLoopsInPreorder()) {
            BasicBlock *H = L->getHeader(), *latch = L->getLoopLatch();
            if (!latch || !isa<CondBrInst>(H->getTerminator()) || !L->isLoopExiting(H) || L->isLoopExiting(latch)) continue;
            // How often the test passes, unless the loop ends elsewhere first.
            auto *count = dyn_cast<SCEVConstant>(SE.getExitCount(L, H));
            if (!count || count->getValue()->isZero()) continue;
            if (!all_of(*H, [](const Instruction &I) {
                    return isa<PHINode, CmpInst, CastInst>(I) || I.isTerminator() || I.isDebugOrPseudoInst();
                }))
                continue;
            if (!LoopRotation(L, &LI, &TTI, &AC, &DT, &SE, nullptr, SQ, false, unsigned(-1), false)) continue;
            changed = true;
            SE.forgetLoop(L);
            compareWithLast(*L, SE);
        }
        if (!changed) return PreservedAnalyses::all();
        PreservedAnalyses PA;
        PA.preserve<LoopAnalysis>();
        PA.preserve<DominatorTreeAnalysis>();
        return PA;
    }

private:
    // The test at the end of L passes a known number of times, while the
    // counter steps from its first value to the last. Any order that does so
    // equals counter != last, if the counter does not come past last before.
    // The number is that of the loop as it is now: LoopRotation may also have
    // merged a body that only steps the counter into the header, and then
    // the test still sees the counter before the step.
    static void compareWithLast(Loop &L, ScalarEvolution &SE) {
        BasicBlock *latch = L.getLoopLatch();
        auto *test = latch ? dyn_cast<CondBrInst>(latch->getTerminator()) : nullptr;
        auto *cmp = test ? dyn_cast<ICmpInst>(test->getCondition()) : nullptr;
        if (!cmp || !cmp->hasOneUse() || cmp->isEquality() || !cmp->getOperand(0)->getType()->isIntegerTy()) return;
        auto *counter = dyn_cast<SCEVAddRecExpr>(SE.getSCEV(cmp->getOperand(0)));
        if (!counter || counter->getLoop() != &L || !counter->isAffine() || !counter->getStepRecurrence(SE)->isOne()) return;
        auto *first = dyn_cast<SCEVConstant>(counter->getStart());
        auto *passes = dyn_cast<SCEVConstant>(SE.getExitCount(&L, latch));
        unsigned width = counter->getType()->getIntegerBitWidth();
        if (!first || !passes || passes->getAPInt().getActiveBits() > width) return;
        bool stay = L.contains(test->getSuccessor(0));
        cmp->setOperand(1, ConstantInt::get(cmp->getOperand(0)->getType(),
                                            first->getAPInt() + passes->getAPInt().zextOrTrunc(width)));
        cmp->setPredicate(stay ? CmpInst::ICMP_NE : CmpInst::ICMP_EQ);
        cmp->setSameSign(false);
    }
};

// Calls to the runtime's memcpy and memset with a constant length of more
// than 8 bytes into XDATA, from XDATA or CODE, become intrinsics the backend
// expands as counted loops. Runs before interprocedural passes change the runtime's
// signatures; address space inference later gives the pointers their
// spaces.
struct RuntimeCopiesPass : PassInfoMixin<RuntimeCopiesPass> {
    PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
        std::vector<CallInst *> work;
        for (const char *name : {"memcpy", "memset"}) {
            Function *F = M.getFunction(name);
            if (!F || F->isDeclaration() || !F->hasFnAttribute(kRuntimeAttr) || F->arg_size() != 3) continue;
            for (User *U : F->users())
                if (auto *CI = dyn_cast<CallInst>(U); CI && CI->getCalledFunction() == F) work.push_back(CI);
        }
        bool changed = false;
        for (CallInst *CI : work) {
            auto *len = dyn_cast<ConstantInt>(CI->getArgOperand(2));
            // Up to 8 bytes would unroll, which is larger than the call.
            if (!len || len->getZExtValue() <= 8 || len->getZExtValue() > 0xffff ||
                objectSpace(CI->getArgOperand(0)) != AS_XDATA)
                continue;
            bool set = CI->getCalledFunction()->getName() == "memset";
            if (!set) {
                int src = objectSpace(CI->getArgOperand(1));
                if (src != AS_XDATA && src != AS_CODE) continue;
            }
            IRBuilder<> B(CI);
            Value *dst = CI->getArgOperand(0);
            if (set)
                B.CreateMemSet(dst, B.CreateTrunc(CI->getArgOperand(1), B.getInt8Ty()), len, MaybeAlign(1));
            else
                B.CreateMemCpy(dst, MaybeAlign(1), CI->getArgOperand(1), MaybeAlign(1), len);
            CI->replaceAllUsesWith(dst);
            CI->eraseFromParent();
            changed = true;
        }
        return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

int originSpace(const Value *V) {
    if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V)) return kAnySpace;
    if (auto *C = dyn_cast<AddrSpaceCastOperator>(V)) {
        unsigned from = C->getSrcAddressSpace();
        if (C->getDestAddressSpace() == AS_GENERIC && (from == AS_XDATA || from == AS_CODE)) return int(from);
    }
    // An offset from such a pointer: the GEP is rebuilt in that space.
    if (auto *G = dyn_cast<GEPOperator>(V)) {
        int sp = originSpace(G->getPointerOperand());
        if (sp >= 0) return sp;
    }
    return kNoSpace;
}

int meetSpace(int a, int b) {
    if (a == kAnySpace) return b;
    if (b == kAnySpace) return a;
    return a == b ? a : kNoSpace;
}

// V, whose origin space is compatible with as, as a pointer in that space.
// A GEP instruction is rebuilt before at.
Value *inSpace(Value *V, unsigned as, Instruction *at) {
    if (auto *C = dyn_cast<AddrSpaceCastOperator>(V)) return C->getOperand(0);
    if (auto *G = dyn_cast<GEPOperator>(V)) {
        Value *base = inSpace(G->getPointerOperand(), as, at);
        std::vector<Value *> idx(G->idx_begin(), G->idx_end());
        if (auto *K = dyn_cast<Constant>(base); K && isa<Constant>(G))
            return ConstantExpr::getGetElementPtr(G->getSourceElementType(), K,
                                                  ArrayRef(reinterpret_cast<Constant *const *>(idx.data()), idx.size()),
                                                  G->getNoWrapFlags());
        auto *N = GetElementPtrInst::Create(G->getSourceElementType(), base, idx, "", at->getIterator());
        N->setNoWrapFlags(G->getNoWrapFlags());
        return N;
    }
    auto *T = PointerType::get(V->getContext(), as);
    if (isa<ConstantPointerNull>(V)) return ConstantPointerNull::get(T);
    if (isa<PoisonValue>(V)) return PoisonValue::get(T);
    return UndefValue::get(T);
}

// Give generic pointer parameters and results of internal functions the
// space every caller passes or every return yields. The body sees an
// addrspacecast of the new parameter, and callers convert the result back,
// so values are unchanged and inference can carry the space inward. Rounds
// repeat because a narrowed parameter can make its callees' arguments
// specific in turn. Functions the harness or assembly may call, and those
// whose address is taken, keep their signature.
struct NarrowPointerArgsPass : PassInfoMixin<NarrowPointerArgsPass> {
    static bool eligible(const Function &F) {
        if (F.isDeclaration() || !F.hasLocalLinkage() || F.isVarArg() || F.hasFnAttribute(Attribute::Naked) ||
            F.hasFnAttribute(kAttrInterrupt) || F.hasFnAttribute(kAttrKeep) || F.hasFnAttribute(kAttrAsmRef))
            return false;
        for (const Use &U : F.uses()) {
            auto *CI = dyn_cast<CallInst>(U.getUser());
            if (!CI || !CI->isCallee(&U) || CI->getFunctionType() != F.getFunctionType() || CI->isMustTailCall())
                return false;
        }
        return !F.use_empty();
    }

    // Rewrite F if any generic parameter or result has one origin space.
    static void narrow(Function &F, SmallPtrSetImpl<Function *> &changed, FunctionAnalysisManager &FAM) {
        LLVMContext &Ctx = F.getContext();
        std::vector<int> spaces(F.arg_size(), kNoSpace);
        std::vector<CallInst *> calls;
        for (User *U : F.users()) calls.push_back(cast<CallInst>(U));
        bool any = false;
        for (Argument &A : F.args()) {
            auto *PT = dyn_cast<PointerType>(A.getType());
            if (!PT || PT->getAddressSpace() != AS_GENERIC || A.hasByValAttr() || A.hasStructRetAttr() ||
                A.hasInAllocaAttr() || A.hasPreallocatedAttr() || A.hasAttribute(Attribute::ByRef))
                continue;
            int sp = kAnySpace;
            for (CallInst *CI : calls) sp = meetSpace(sp, originSpace(CI->getArgOperand(A.getArgNo())));
            if (sp >= 0) spaces[A.getArgNo()] = sp, any = true;
        }
        int retSpace = kNoSpace;
        auto *RT = dyn_cast<PointerType>(F.getReturnType());
        if (RT && RT->getAddressSpace() == AS_GENERIC) {
            int sp = kAnySpace;
            bool sawReturn = false;
            for (BasicBlock &BB : F)
                if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator()))
                    sp = meetSpace(sp, originSpace(R->getReturnValue())), sawReturn = true;
            if (sawReturn && sp >= 0) retSpace = sp, any = true;
        }
        if (!any) return;

        std::vector<Type *> params;
        for (Argument &A : F.args())
            params.push_back(spaces[A.getArgNo()] >= 0 ? PointerType::get(Ctx, spaces[A.getArgNo()]) : A.getType());
        Type *ret = retSpace >= 0 ? PointerType::get(Ctx, retSpace) : F.getReturnType();
        FunctionType *FT = FunctionType::get(ret, params, false);
        Function *NF = Function::Create(FT, F.getLinkage(), F.getAddressSpace(), "", F.getParent());
        NF->copyAttributesFrom(&F);
        NF->copyMetadata(&F, 0);
        NF->takeName(&F);
        NF->splice(NF->begin(), &F);
        IRBuilder<> B(&*NF->getEntryBlock().getFirstInsertionPt());
        for (Argument &A : F.args()) {
            Argument *N = NF->getArg(A.getArgNo());
            N->takeName(&A);
            if (spaces[A.getArgNo()] >= 0) A.replaceAllUsesWith(B.CreateAddrSpaceCast(N, A.getType()));
            else A.replaceAllUsesWith(N);
        }
        if (retSpace >= 0)
            for (BasicBlock &BB : *NF)
                if (auto *R = dyn_cast<ReturnInst>(BB.getTerminator()))
                    R->setOperand(0, inSpace(R->getReturnValue(), retSpace, R));

        for (CallInst *CI : calls) {
            std::vector<Value *> args;
            for (unsigned i = 0; i < CI->arg_size(); ++i)
                args.push_back(spaces[i] >= 0 ? inSpace(CI->getArgOperand(i), spaces[i], CI) : CI->getArgOperand(i));
            auto *N = CallInst::Create(FT, NF, args, "", CI->getIterator());
            N->setCallingConv(CI->getCallingConv());
            N->setAttributes(CI->getAttributes());
            N->setTailCallKind(CI->getTailCallKind());
            N->copyMetadata(*CI);
            Value *result = N;
            if (retSpace >= 0 && !CI->use_empty())
                result = new AddrSpaceCastInst(N, CI->getType(), "", std::next(N->getIterator()));
            CI->replaceAllUsesWith(result);
            N->takeName(CI);
            changed.insert(CI->getFunction());
            CI->eraseFromParent();
        }
        // F may be in the set as the caller of a function narrowed before it.
        changed.erase(&F);
        changed.insert(NF);
        FAM.clear(F, NF->getName());
        F.eraseFromParent();
    }

    PreservedAnalyses run(Module &M, ModuleAnalysisManager &MAM) {
        FunctionAnalysisManager &FAM = MAM.getResult<FunctionAnalysisManagerModuleProxy>(M).getManager();
        bool any = false;
        for (unsigned round = 0; round < 16; ++round) {
            SmallPtrSet<Function *, 16> changed;
            std::vector<Function *> work;
            for (Function &F : M)
                if (eligible(F)) work.push_back(&F);
            for (Function *F : work) narrow(*F, changed, FAM);
            if (changed.empty()) break;
            any = true;
            for (Function *F : changed) {
                FAM.invalidate(*F, PreservedAnalyses::none());
                PreservedAnalyses PA = InferAddressSpacesPass(AS_GENERIC).run(*F, FAM);
                FAM.invalidate(*F, PA);
                for (Instruction &I : make_early_inc_range(instructions(*F)))
                    if (isInstructionTriviallyDead(&I)) I.eraseFromParent();
            }
        }
        return any ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

// Gives the allocas of a function that only one context runs an XDATA object
// each. Frames are static, so such a local has one address anyway; as an
// object, that address is a constant and its space is known in every callee
// it is passed to. The backend places the object in its function's XRAM
// frame (kAttrFrame). Functions that a handler shares with another context
// keep their allocas, because the backend gives each context a copy. So do
// runtime functions, which operations formed later may still call from
// another context. Runs after all inlining: a copy of the function would
// share the object.
struct FixedFramesPass : PassInfoMixin<FixedFramesPass> {
    PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
        Contexts ctx = contextsOf(M);
        bool any = false;
        for (Function &F : M) {
            if (F.isDeclaration() || F.hasFnAttribute(Attribute::Naked) || F.hasFnAttribute(kRuntimeAttr) ||
                ctx.count(&F) != 1)
                continue;
            std::vector<AllocaInst *> work;
            for (Instruction &I : F.getEntryBlock())
                if (auto *AI = dyn_cast<AllocaInst>(&I); AI && AI->isStaticAlloca() && !AI->isArrayAllocation())
                    work.push_back(AI);
            for (AllocaInst *AI : work) {
                for (User *U : make_early_inc_range(AI->users()))
                    if (auto *II = dyn_cast<IntrinsicInst>(U); II && II->isLifetimeStartOrEnd()) II->eraseFromParent();
                Type *T = AI->getAllocatedType();
                auto *GV = new GlobalVariable(M, T, false, GlobalValue::InternalLinkage, UndefValue::get(T),
                                              F.getName() + "." + (AI->hasName() ? AI->getName() : "local"), nullptr,
                                              GlobalValue::NotThreadLocal, AS_XDATA);
                GV->setAlignment(Align(1));
                GV->addAttribute(kAttrFrame, F.getName());
                AI->replaceAllUsesWith(ConstantExpr::getAddrSpaceCast(GV, AI->getType()));
                AI->eraseFromParent();
                any = true;
            }
        }
        return any ? PreservedAnalyses::none() : PreservedAnalyses::all();
    }
};

// Loads only the bytes of an integer that its users look at, such as the one
// byte that holds a tested bitfield. Volatile loads stay as they are.
struct NarrowLoadsPass : PassInfoMixin<NarrowLoadsPass> {
    // The bits of a load that its users can depend on.
    static APInt demandedBits(const LoadInst &L) {
        unsigned w = L.getType()->getIntegerBitWidth();
        APInt bits(w, 0);
        for (const User *U : L.users()) {
            auto *I = cast<Instruction>(U);
            const ConstantInt *K = I->getNumOperands() > 1 ? dyn_cast<ConstantInt>(I->getOperand(1)) : nullptr;
            if (I->getOpcode() == Instruction::And && K) bits |= K->getValue();
            else if (I->getOpcode() == Instruction::LShr && K && K->getValue().ult(w))
                bits |= APInt::getBitsSetFrom(w, unsigned(K->getZExtValue()));
            else if (isa<TruncInst>(I)) bits |= APInt::getLowBitsSet(w, I->getType()->getIntegerBitWidth());
            else return APInt::getAllOnes(w);
        }
        return bits;
    }

    PreservedAnalyses run(Function &F, FunctionAnalysisManager &) {
        bool changed = false;
        for (Instruction &I : make_early_inc_range(instructions(F))) {
            auto *L = dyn_cast<LoadInst>(&I);
            if (!L || !L->isSimple() || !L->getType()->isIntegerTy()) continue;
            unsigned w = L->getType()->getIntegerBitWidth();
            if (w != 16 && w != 32) continue;
            APInt bits = demandedBits(*L);
            if (bits.isZero()) continue;
            unsigned first = bits.countr_zero() / 8, bytes = (bits.getActiveBits() + 7) / 8 - first;
            if (bytes == 3 || bytes * 8 == w) continue;
            // The other bytes read as zero, which no user can tell. Flags on
            // the users were deduced from the real value, but drop them.
            for (User *U : L->users()) cast<Instruction>(U)->dropPoisonGeneratingFlags();
            IRBuilder<> B(L);
            Value *P = L->getPointerOperand();
            if (first) P = B.CreateInBoundsPtrAdd(P, B.getInt16(first));
            Value *V = B.CreateZExt(B.CreateAlignedLoad(B.getIntNTy(bytes * 8), P, Align(1)), L->getType());
            if (first) V = B.CreateShl(V, first * 8);
            L->replaceAllUsesWith(V);
            L->eraseFromParent();
            changed = true;
        }
        if (!changed) return PreservedAnalyses::all();
        PreservedAnalyses PA;
        PA.preserveSet<CFGAnalyses>();
        return PA;
    }
};

// A repeated choice between two ways of accessing an array can keep
// DPTR from staying live across iterations. Only spend flash on duplicating
// the common path for a fixed, substantial number of iterations.
struct UnswitchArraysPass : PassInfoMixin<UnswitchArraysPass> {
    PreservedAnalyses run(Loop &L, LoopAnalysisManager &AM, LoopStandardAnalysisResults &AR, LPMUpdater &U) {
        if (!L.isInnermost() || AR.SE.getSmallConstantTripCount(&L) < 8) return PreservedAnalyses::all();
        unsigned loads = 0;
        for (auto *BB : L.blocks())
            for (auto &I : *BB) {
                if (auto *call = dyn_cast<CallBase>(&I); call && call->isInlineAsm()) return PreservedAnalyses::all();
                if (auto *r = dyn_cast<LoadInst>(&I); r && r->getPointerAddressSpace() == AS_XDATA &&
                    r->getType()->isIntegerTy(8) && isa<GetElementPtrInst>(r->getPointerOperand()))
                    ++loads;
            }
        if (loads < 2) return PreservedAnalyses::all();
        return SimpleLoopUnswitchPass(/*NonTrivial=*/true).run(L, AM, AR, U);
    }
};

// Constant propagation can leave a search loop with no body, just
// different initial and back-edge values feeding its tests. Let LLVM
// peel those tests apart, then thread the now predictable branches.
// Only peel a single block of boolean logic and PHIs.
struct PeelControlPass : PassInfoMixin<PeelControlPass> {
    PreservedAnalyses run(Loop &L, LoopAnalysisManager &AM, LoopStandardAnalysisResults &AR, LPMUpdater &U) {
        if (L.getNumBlocks() != 1) return PreservedAnalyses::all();
        for (auto &I : *L.getHeader()) {
            if (isa<PHINode, CondBrInst>(I)) continue;
            if (!I.getType()->isIntegerTy(1) || !I.isBitwiseLogicOp()) return PreservedAnalyses::all();
        }
        return LoopFullUnrollPass().run(L, AM, AR, U);
    }
};

void registerTargetPasses(PassBuilder &PB) {
    PB.registerPipelineParsingCallback(
        [](StringRef name, LoopPassManager &LPM, ArrayRef<PassBuilder::PipelineElement>) {
            if (name == "mcc51-peel-control") {
                LPM.addPass(PeelControlPass());
                return true;
            }
            if (name != "mcc51-unswitch-arrays") return false;
            LPM.addPass(UnswitchArraysPass());
            return true;
        });
    PB.registerPipelineParsingCallback(
        [](StringRef name, ModulePassManager &MPM, ArrayRef<PassBuilder::PipelineElement>) {
            if (name == "mcc51-specialize-globals") {
                MPM.addPass(SpecializeGlobalsPass());
                return true;
            }
            if (name == "mcc51-known-pointers") {
                MPM.addPass(KnownPointersPass());
                return true;
            }
            if (name == "mcc51-runtime-copies") {
                MPM.addPass(RuntimeCopiesPass());
                return true;
            }
            if (name == "mcc51-forget-prices") {
                MPM.addPass(ForgetPricesPass());
                return true;
            }
            if (name == "mcc51-fixed-frames") {
                MPM.addPass(FixedFramesPass());
                return true;
            }
            if (name == "mcc51-narrow-pointer-args") {
                MPM.addPass(NarrowPointerArgsPass());
                return true;
            }
            return false;
        });
    PB.registerPipelineParsingCallback(
        [](StringRef name, FunctionPassManager &FPM, ArrayRef<PassBuilder::PipelineElement>) {
            if (name == "mcc51-infer-address-spaces") {
                FPM.addPass(InferAddressSpacesPass(AS_GENERIC));
                return true;
            }
            if (name == "mcc51-price-calls") {
                FPM.addPass(PriceCallsPass());
                return true;
            }
            if (name == "mcc51-narrow-loads") {
                FPM.addPass(NarrowLoadsPass());
                return true;
            }
            return false;
        });
}

struct PassManagers {
    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CGAM;
    ModuleAnalysisManager MAM;
    PassBuilder PB;

    PassManagers() {
        registerTargetPasses(PB);
        PB.registerModuleAnalyses(MAM);
        PB.registerCGSCCAnalyses(CGAM);
        PB.registerFunctionAnalyses(FAM);
        PB.registerLoopAnalyses(LAM);
        PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);
    }
};

// For a function that hot calls were inlined in: what the inliner's own
// pipeline does after each call.
const char *const kInlinedPipeline =
    "sroa<modify-cfg>,early-cse<memssa>,instcombine<no-verify-fixpoint>,mcc51-infer-address-spaces,"
    "simplifycfg,gvn,sccp,dse,adce,simplifycfg,instcombine<no-verify-fixpoint>";

} // namespace

bool Program::optimize(const std::string &pipeline) {
    return runPasses(pipeline.empty() ? kDefaultPipeline : pipeline);
}

// Give loads and stores through a generic pointer the space it is known to
// come from, and drop conversions to generic and back. Address space
// inference has done this except for volatile accesses, which it skips.
static void specializeAccesses(Module &M) {
    for (Function &F : M) {
        SmallVector<WeakTrackingVH, 16> dead;
        for (Instruction &I : make_early_inc_range(instructions(F))) {
            if (auto *C = dyn_cast<AddrSpaceCastInst>(&I)) {
                Value *P = C->getPointerOperand();
                if (C->getSrcAddressSpace() != AS_GENERIC || originSpace(P) != int(C->getDestAddressSpace())) continue;
                C->replaceAllUsesWith(inSpace(P, C->getDestAddressSpace(), C));
                dead.push_back(C);
            } else if (Value *P = getLoadStorePointerOperand(&I)) {
                int space = P->getType()->getPointerAddressSpace() == AS_GENERIC ? originSpace(P) : kNoSpace;
                if (space < 0) continue;
                // Only the address: a store may also store that pointer.
                unsigned op = isa<LoadInst>(I) ? LoadInst::getPointerOperandIndex() : StoreInst::getPointerOperandIndex();
                I.setOperand(op, inSpace(P, unsigned(space), &I));
                dead.push_back(P);
            }
        }
        RecursivelyDeleteTriviallyDeadInstructionsPermissive(dead);
    }
}

// Make a boolean of every byte that starts at 0, only ever holds 0 or 1 and
// is only loaded and stored, so that the backend can keep it in a bit. The
// optimizer does this unless the byte is volatile or is stored a computed
// value. A volatile access stays one access, now to a bit.
static void shrinkFlags(Module &M) {
    const DataLayout &DL = M.getDataLayout();
    Type *I1 = Type::getInt1Ty(M.getContext());
    auto isFlag = [&](GlobalVariable &GV) {
        if (!GV.getValueType()->isIntegerTy(8) || GV.getAddressSpace() != AS_XDATA || !GV.hasLocalLinkage() ||
            GV.isConstant() || !GV.hasInitializer() || !GV.getInitializer()->isNullValue() || GV.hasSection() ||
            GV.getMetadata(kMDAt) || GV.getMetadata(kAttrAsmRef))
            return false;
        GV.removeDeadConstantUsers();
        return all_of(GV.uses(), [&](Use &U) {
            if (auto *L = dyn_cast<LoadInst>(U.getUser())) return L->getType()->isIntegerTy(8);
            auto *S = dyn_cast<StoreInst>(U.getUser());
            return S && U.getOperandNo() == StoreInst::getPointerOperandIndex() &&
                   S->getValueOperand()->getType()->isIntegerTy(8) &&
                   computeKnownBits(S->getValueOperand(), DL, nullptr, S).countMinLeadingZeros() >= 7;
        });
    };
    for (GlobalVariable &GV : make_early_inc_range(M.globals())) {
        if (!isFlag(GV)) continue;
        auto *N = new GlobalVariable(M, I1, false, GV.getLinkage(), ConstantInt::getFalse(I1), "", &GV,
                                     GV.getThreadLocalMode(), GV.getAddressSpace());
        N->copyAttributesFrom(&GV);
        N->copyMetadata(&GV, 0);
        for (User *U : make_early_inc_range(GV.users())) {
            auto *I = cast<Instruction>(U);
            IRBuilder<> B(I);
            if (auto *L = dyn_cast<LoadInst>(I)) {
                L->replaceAllUsesWith(B.CreateZExt(B.CreateLoad(I1, N, L->isVolatile()), L->getType()));
            } else {
                auto *S = cast<StoreInst>(I);
                B.CreateStore(B.CreateTrunc(S->getValueOperand(), I1), N, S->isVolatile());
            }
            I->eraseFromParent();
        }
        N->takeName(&GV);
        GV.eraseFromParent();
    }
}

bool Program::finish(const std::string &pipeline) {
    if (!pipeline.empty()) return true;
    if (profile_) {
        PassManagers passes;
        FunctionPassManager FPM;
        cantFail(passes.PB.parsePassPipeline(FPM, kInlinedPipeline));
        for (Function *F : inlineHotCalls(*module_, sources_, *profile_, verbose_)) FPM.run(*F, passes.FAM);
    }
    if (!runPasses(kFinalPipeline)) return false;
    specializeAccesses(*module_);
    shrinkFlags(*module_);
    recognizeCopyLoops();
    // The last passes can form new operations too.
    if (lowerOps()) {
        linkRuntime();
        internalize(false);
    }
    for (Function &F : *module_)
        if (!F.isDeclaration()) splitConditions(F);
    return errors_ == 0;
}

bool Program::runPasses(const std::string &pipeline) {
    PassManagers passes;
    ModulePassManager MPM;
    if (auto err = passes.PB.parsePassPipeline(MPM, pipeline)) {
        errs() << "mcc51: invalid pass pipeline: " << toString(std::move(err)) << "\n";
        return false;
    }
    MPM.run(*module_, passes.MAM);
    return true;
}

void Program::recognizeCopyLoops() {
    Module &M = *module_;
    // Loop idiom recognition forms only what library info allows: memcpy
    // and memset here, never other functions. The freestanding attribute
    // would allow none, so it is lifted for this pass.
    std::vector<Function *> freestanding;
    std::set<const Instruction *> before;
    for (Function &F : M) {
        if (F.hasFnAttribute("no-builtins")) {
            F.removeFnAttr("no-builtins");
            freestanding.push_back(&F);
        }
        for (Instruction &I : instructions(F))
            if (isa<MemIntrinsic>(I)) before.insert(&I);
    }
    TargetLibraryInfoImpl TLII(M.getTargetTriple());
    TLII.disableAllFunctions();
    TLII.setAvailable(LibFunc_memcpy);
    TLII.setAvailable(LibFunc_memset);
    LoopAnalysisManager LAM;
    FunctionAnalysisManager FAM;
    CGSCCAnalysisManager CGAM;
    ModuleAnalysisManager MAM;
    FAM.registerPass([&] { return TargetLibraryAnalysis(TLII); });
    PassBuilder PB;
    PB.registerModuleAnalyses(MAM);
    PB.registerCGSCCAnalyses(CGAM);
    PB.registerFunctionAnalyses(FAM);
    PB.registerLoopAnalyses(LAM);
    PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);
    PB.registerPipelineParsingCallback(
        [](StringRef name, FunctionPassManager &FPM, ArrayRef<PassBuilder::PipelineElement>) {
            if (name == "mcc51-rotate-copy-loops") FPM.addPass(RotateCopyLoopsPass());
            else if (name == "mcc51-rotate-counted-loops") FPM.addPass(RotateCountedLoopsPass());
            else return false;
            return true;
        });
    ModulePassManager MPM;
    cantFail(PB.parsePassPipeline(MPM, "function(loop-simplify,lcssa,mcc51-rotate-copy-loops,loop(loop-idiom,"
                                       "loop-deletion),simplifycfg,instcombine<no-verify-fixpoint>,"
                                       "loop-simplify,lcssa,mcc51-rotate-counted-loops,simplifycfg)"));
    MPM.run(M, MAM);
    for (Function *F : freestanding) F->addFnAttr("no-builtins");
    // Keep what the backend expands well: a few bytes unrolled, or a
    // counted loop into XDATA. Other new ones become byte loops again, as
    // they were, and so does any intrinsic the backend cannot expand, such
    // as a converted runtime call whose pointer lost its space.
    TargetTransformInfo TTI(M.getDataLayout());
    std::vector<MemIntrinsic *> undo;
    for (Function &F : M)
        for (Instruction &I : instructions(F)) {
            auto *MI = dyn_cast<MemIntrinsic>(&I);
            if (!MI) continue;
            auto n = constantLength(*MI);
            bool keep = before.count(MI) ? (n && *n <= 64) || countedLoop(*MI) // what the backend expands
                                         : (n && *n <= 8) || countedLoop(*MI); // and does well
            if (!keep) undo.push_back(MI);
        }
    for (MemIntrinsic *MI : undo) {
        if (auto *MC = dyn_cast<MemCpyInst>(MI)) expandMemCpyAsLoop(MC, TTI);
        else if (auto *MS = dyn_cast<MemSetInst>(MI)) expandMemSetAsLoop(MS);
        else if (!expandMemMoveAsLoop(cast<MemMoveInst>(MI), TTI)) continue;
        MI->eraseFromParent();
    }
}

// SFRs that generated code uses as scratch or for its stack and banks.
// Reading SP is allowed, for stack measurements. With a second data
// pointer, its registers and INSCON are the compiler's too.
static const char *compilerSfr(unsigned as, unsigned addr, bool store, const CpuProfile &cpu) {
    if (as == AS_SFR) {
        if (cpu.dualDptr && addr == kSfrDpl1) return "DPL1";
        if (cpu.dualDptr && addr == kSfrDph1) return "DPH1";
        if (cpu.dualDptr && addr == kSfrInscon) return "INSCON";
        switch (addr) {
        case 0x81: return store ? "SP" : nullptr;
        case 0x82: return "DPL";
        case 0x83: return "DPH";
        case 0xd0: return "PSW";
        case 0xe0: return "ACC";
        case 0xf0: return "B";
        default: return nullptr;
        }
    }
    switch (addr & 0xf8) {
    case 0xd0: return "a PSW bit";
    case 0xe0: return "an ACC bit";
    case 0xf0: return "a B bit";
    default: return nullptr;
    }
}

bool Program::verify(bool final) {
    Module &M = *module_;
    unsigned before = errors_;
    std::string text;
    raw_string_ostream os(text);
    if (verifyModule(M, &os)) {
        error("mcc51.program", "invalid IR: " + text);
        return false;
    }
    if (!final) return true;
    static const StringSet<> runtime = {kCriticalEnter, kCriticalRestore};
    std::map<std::string, std::vector<std::string>> undefined;
    for (Function &F : M) {
        if (F.isDeclaration()) {
            if (F.isIntrinsic() || F.use_empty() || runtime.contains(F.getName())) continue;
            for (User *U : F.users())
                if (auto *I = dyn_cast<Instruction>(U))
                    undefined[F.getName().str()].push_back(where(*I));
            continue;
        }
        if (F.isVarArg()) error(where(F), "variadic function definitions are not supported: " + F.getName().str());
        for (Instruction &I : instructions(F)) {
            if (I.getType()->isFloatingPointTy() || isa<FPMathOperator>(&I)) {
                error(where(I), "floating-point arithmetic is not supported");
                continue;
            }
            if (auto *AI = dyn_cast<AllocaInst>(&I))
                if (!AI->isStaticAlloca()) error(where(I), "variable-length arrays are not supported");
            if (auto *CB = dyn_cast<CallBase>(&I)) {
                if (Function *callee = CB->getCalledFunction(); callee && callee->isVarArg() &&
                                                               !callee->isDeclaration())
                    error(where(I), "calls to variadic functions are not supported");
            }
            auto checkPtr = [&](Value *P, bool store) {
                unsigned as = P->getType()->getPointerAddressSpace();
                if (!isKnownAddrSpace(as)) error(where(I), "unknown address space " + std::to_string(as));
                else if (as == AS_PDATA) error(where(I), "__pdata is not supported");
                else if (store && as == AS_CODE) error(where(I), "store to __code memory");
                else if (auto *GV = dyn_cast<GlobalVariable>(P->stripPointerCasts()); GV && (as == AS_SFR || as == AS_BIT))
                    if (MDNode *at = GV->getMetadata(kMDAt)) {
                        auto addr = mdconst::extract<ConstantInt>(at->getOperand(0))->getZExtValue();
                        if (const char *r = compilerSfr(as, unsigned(addr), store, *cpu_))
                            error(where(I), std::string(r) + " belongs to the compiler; C code may not " +
                                                (store ? "write" : "read") + " it");
                    }
            };
            if (auto *LI = dyn_cast<LoadInst>(&I)) checkPtr(LI->getPointerOperand(), false);
            if (auto *SI = dyn_cast<StoreInst>(&I)) checkPtr(SI->getPointerOperand(), true);
            if (isa<AtomicRMWInst>(&I) || isa<AtomicCmpXchgInst>(&I) || isa<FenceInst>(&I))
                error(where(I), "atomic operations are not supported");
        }
    }
    for (GlobalVariable &GV : M.globals()) {
        if (GV.getName().starts_with("llvm.")) continue;
        unsigned as = GV.getAddressSpace();
        if (as == AS_PDATA) error(where(GV), "__pdata is not supported");
        if (!isKnownAddrSpace(as)) error(where(GV), "unknown address space");
        if (GV.getValueType()->isFloatingPointTy()) error(where(GV), "floating-point objects are not supported");
    }
    checkPointerRanges(M, [&](const std::string &loc, const std::string &msg) { error(loc, msg); });
    for (auto &[name, sites] : undefined) {
        std::string msg = "undefined reference to '" + name + "'";
        if (sites.size() > 1) msg += " (and " + std::to_string(sites.size() - 1) + " more)";
        error(sites.front(), msg);
    }
    return errors_ == before;
}

} // namespace mcc51

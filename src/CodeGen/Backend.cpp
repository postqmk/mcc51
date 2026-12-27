// MCS-51 code generation driver: placement, selection, allocation, static
// frame overlay, assembly output and the sdas8051/sdld invocation.
#include "CodeGen/Backend.h"
#include "AsmText.h"
#include "CodeGen/Context.h"
#include "CodeGen/Emit.h"
#include "CodeGen/Frequency.h"
#include "CodeGen/ISel.h"
#include "CodeGen/Outline.h"
#include "CodeGen/Peephole.h"
#include "CodeGen/Prepare.h"
#include "CodeGen/RegAlloc.h"
#include "Program.h"
#include "Target.h"
#include "Util.h"

#include <regex>
#include <sstream>
#include <llvm/IR/Constants.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/InlineAsm.h>
#include <llvm/IR/Operator.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Format.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <bit>
#include <functional>
#include <cctype>
#include <limits>
#include <map>
#include <set>
#include <tuple>

using namespace llvm;
using mcc51::mir::Inst;
using mcc51::mir::Op;
using mcc51::mir::Operand;

namespace mcc51 {

namespace {

std::string hex(unsigned v, int digits = 4) {
    std::string s;
    raw_string_ostream(s) << format_hex(v, digits + 2);
    return s;
}

// Identifier-like tokens of assembly text, for equates and asm calls.
std::set<std::string> tokens(const std::string &text) {
    std::set<std::string> out;
    size_t i = 0, n = text.size();
    auto start = [](char c) { return std::isalpha((unsigned char)c) || c == '_' || c == '$' || c == '.'; };
    auto part = [&](char c) { return start(c) || std::isdigit((unsigned char)c); };
    while (i < n) {
        char c = text[i];
        if (c == ';') {
            while (i < n && text[i] != '\n') ++i;
            continue;
        }
        if (std::isdigit((unsigned char)c)) {
            while (i < n && part(text[i])) ++i;
            continue;
        }
        if (start(c)) {
            size_t j = i;
            while (j < n && part(text[j])) ++j;
            out.insert(text.substr(i, j - i));
            i = j;
            continue;
        }
        ++i;
    }
    return out;
}

// Rough stack use of inline assembly: pushes, or a call's return address.
unsigned asmStack(const std::string &text) {
    unsigned pushes = 0, calls = 0;
    SmallVector<StringRef, 32> lines;
    StringRef(text).split(lines, '\n');
    for (StringRef line : lines) {
        std::string t = line.trim().lower();
        if (StringRef(t).starts_with("push")) ++pushes;
        if (StringRef(t).starts_with("lcall") || StringRef(t).starts_with("acall")) calls = 2;
    }
    return pushes + calls;
}

constexpr unsigned kDirectEnd = 0x80; // slots and __data must be directly addressable
constexpr unsigned kIramEnd = 0x100;

struct FuncInfo {
    llvm::Function *F = nullptr;
    mir::Function MF;
    std::vector<int> callees;
    std::vector<int> callers;
    int root = -1;
    unsigned ownStack = 0;
    unsigned depth = 0;
    mir::PhysMask special = 0; // A, B, DPL, DPH and CY (for all of PSW) it or its calls may change,
                               // and the extension state bits below
    unsigned frameOffset = 0, xframeOffset = 0;
};

class Backend {
public:
    Backend(Module &M, const BackendOptions &opts) : M(M), opts(opts), C(M) {
        C.quiet = opts.quiet;
        C.cpu = opts.cpu;
    }
    bool run();
    // Everything up to and including the IRAM layout.
    bool layout();

    // An XDATA object every use of which loads or stores at a fixed offset.
    struct Promotable {
        std::string name;
        unsigned size = 0, accesses = 0;
    };
    const std::vector<Promotable> &promotable() const { return promotable_; }
    unsigned directFree() const { return frameEnd < kDirectEnd ? kDirectEnd - frameEnd : 0; }
    // After a layout whose static frames did not fit: the function with the
    // largest frame on the calls that make a context large, other than
    // those in done, by the name it had before interrupt cloning. Empty if
    // there is none.
    std::string demotionCandidate(const std::set<std::string> &done) const;

private:
    Module &M;
    const BackendOptions &opts;
    Context C;
    std::vector<FuncInfo> funcs;
    std::map<const llvm::Function *, int> index;
    std::vector<int> roots; // main first, then interrupt handlers
    int mainIdx = -1;
    std::set<int> banks{0};
    std::vector<bool> reserved = std::vector<bool>(kIramEnd, false);
    std::vector<GlobalVariable *> dataVars, idataVars, bitVars;
    std::vector<Promotable> promotable_;
    std::map<llvm::Function *, unsigned> frameObjects_; // bytes of fixed locals per function
    std::map<std::string, unsigned> equates; // program-wide symbol names
    std::map<std::string, std::map<std::string, unsigned>> unitEquates; // C names, per unit
    std::vector<std::pair<unsigned, std::string>> iramInit; // address, byte expression
    unsigned frameBase = 0, frameEnd = 0, stackStart = 0, stackNeed = 0, xovlSize = 0;
    std::vector<Fragment> fragments;
    // For each context whose frames did not fit: its deepest calls, from the
    // root, with the bytes of each frame.
    std::vector<std::vector<std::pair<int, unsigned>>> overflow_;
    std::vector<std::string> asmFiles;
    struct Gap {
        std::string text;
        unsigned size = 0;
    };
    std::map<int, Gap> gaps; // constants behind the vectors, by vector
    std::vector<std::string> unitOrder; // of the assembly files
    bool handPaged = false; // a hand-written ACALL or AJMP pins file order
    bool handAreas = false; // inline assembly depends on the original code areas
    std::set<std::string> movableUnits; // code only, no inline assembly
    std::set<std::string> splittableUnits; // may contain data, no inline assembly
    std::map<int, unsigned> codeAreas; // first function or fragment in a group -> linker area
    // Per unit assembly file: 1-based line of each call or long jump site.
    std::map<std::string, std::map<int, std::pair<std::string, int>>> siteLines;
    // The same for the first instruction of each IR block, for the profile map.
    std::map<std::string, std::map<int, const BasicBlock *>> blockLines;
    // The line of each function's label, its name, and whether nothing runs
    // into it, so that filler can go in front.
    struct FunctionLine {
        std::string name;
        bool fillable;
        int group; // index in code at the start of a group, -1 inside it
    };
    std::map<std::string, std::map<int, FunctionLine>> functionLines;
    std::map<std::string, unsigned> filler; // bytes in front of a function
    const BasicBlock *passBlock = nullptr;
    bool writeProfileMap();
    std::vector<LinkedModule> linked;
    std::string programAsm;
    std::string programUnit() const {
        std::string base = opts.output;
        if (StringRef(base).ends_with(".hex")) base.resize(base.size() - 4);
        return base + "_data";
    }

    bool placeGlobals();
    void layoutXram();
    std::pair<unsigned, unsigned> xramSizes() const;
    bool checkXram();
    bool selectAll();
    void mergeFramelessClones();
    bool buildCallGraph();
    bool rejectRecursion();
    void computeRegUse();
    void insertFrameCode();
    bool layoutFrames();
    void dropUnreadResults(const std::vector<int> &calleesFirst, const std::map<int, int> &bySym,
                           const std::set<const llvm::Function *> &cloned);
    bool mainReturns() const;
    unsigned worstStack();
    bool checkAbsoluteXdata();
    std::map<const GlobalVariable *, int> fillGaps() const;
    bool emitUnits();
    bool emitProgramModule();
    // 0 linked, 1 linked except for 2 KiB page errors (pageErrorsOk only),
    // -1 failed.
    int assembleAndLink(bool pageErrorsOk = false);
    bool relaxPagedSites();
    bool keepMovxGaps();
    std::vector<bool> hotFunctions();
    void estimateRuns();
    bool movable(const Inst &I) const;
    void outline(const std::vector<bool> &handler);

public:
    BackendResult result() const {
        BackendResult r{linked, frameBase, frameEnd, stackStart, stackNeed, xovlSize, {}};
        for (const auto &[GV, p] : C.globals)
            if (p.kind == GlobalPlace::Data && opts.promote.count(GV->getName().str()))
                r.direct.push_back({C.sym(p.sym), p.unit, p.addr, std::max(1u, p.size), false});
        for (const GlobalVariable *GV : bitVars) {
            const GlobalPlace &p = C.globals.at(GV);
            r.direct.push_back({C.sym(p.sym), p.unit, p.addr, 1, true});
        }
        std::sort(r.direct.begin(), r.direct.end(), [](const auto &a, const auto &b) {
            return std::tie(a.bit, a.address) < std::tie(b.bit, b.address);
        });
        return r;
    }

private:

    bool serialize(const Constant *K, std::vector<std::string> &out);
    bool pointerExpr(const Constant *K, std::string &expr, unsigned toSpace);
    std::vector<int> topoOrder();
};

// The value of a constant pointer in address space toSpace, as assembly.
bool Backend::pointerExpr(const Constant *K, std::string &expr, unsigned toSpace) {
    // A symbol plus offset, or with no symbol a number in address space `as`.
    const GlobalValue *base = nullptr;
    int64_t offset = 0;
    std::function<bool(const Constant *)> resolve = [&](const Constant *V) -> bool {
        if (isa<ConstantPointerNull>(V)) return true;
        if (auto *GV = dyn_cast<GlobalValue>(V)) {
            base = GV;
            return true;
        }
        auto *CE = dyn_cast<ConstantExpr>(V);
        if (!CE) return false;
        switch (CE->getOpcode()) {
        case Instruction::GetElementPtr: {
            APInt off(16, 0);
            if (!cast<GEPOperator>(CE)->accumulateConstantOffset(C.DL, off) || !resolve(CE->getOperand(0))) return false;
            offset += off.getSExtValue();
            return true;
        }
        case Instruction::AddrSpaceCast: {
            if (!resolve(CE->getOperand(0))) return false;
            unsigned from = CE->getOperand(0)->getType()->getPointerAddressSpace();
            unsigned to = CE->getType()->getPointerAddressSpace();
            // A number moves between the windows here; null stays null. A
            // symbol moves below, by where its object is placed.
            if (!base && (offset & 0xffff)) {
                if (from == AS_XDATA && to == AS_GENERIC) offset += kGenericXdataBase;
                else if (from == AS_GENERIC && to == AS_XDATA) offset -= kGenericXdataBase;
            }
            return true;
        }
        case Instruction::BitCast:
        case Instruction::PtrToInt:
            return resolve(CE->getOperand(0));
        case Instruction::IntToPtr:
            if (auto *CI = dyn_cast<ConstantInt>(CE->getOperand(0))) {
                offset = int64_t(CI->getZExtValue());
                return true;
            }
            return false;
        default:
            return false;
        }
    };
    if (!resolve(K)) return false;
    if (!base) {
        expr = hex(unsigned(offset & 0xffff));
        return true;
    }
    std::string sym;
    if (auto *F = dyn_cast<llvm::Function>(base)) {
        sym = C.asmName(*F);
    } else if (auto *GV = dyn_cast<GlobalVariable>(base)) {
        auto it = C.globals.find(GV);
        if (it == C.globals.end()) return false;
        sym = C.sym(it->second.sym);
        if (toSpace == AS_GENERIC) {
            if (it->second.kind == GlobalPlace::Xram) offset += kGenericXdataBase;
            else if (it->second.kind != GlobalPlace::Code)
                C.error(where(*GV), "address of an IRAM object in a generic pointer initializer");
        }
    } else {
        return false;
    }
    expr = offset ? "(" + sym + " + " + hex(unsigned(offset & 0xffff)) + ")" : sym;
    return true;
}

bool Backend::serialize(const Constant *K, std::vector<std::string> &out) {
    Type *T = K->getType();
    unsigned size = unsigned(C.DL.getTypeAllocSize(T).getFixedValue());
    if (isa<ConstantAggregateZero>(K) || isa<UndefValue>(K)) {
        out.insert(out.end(), size, "0x00");
        return true;
    }
    if (auto *CI = dyn_cast<ConstantInt>(K)) {
        const APInt &v = CI->getValue();
        for (unsigned i = 0; i < size; ++i)
            out.push_back(i * 8 < v.getBitWidth()
                              ? hex(unsigned(v.extractBitsAsZExtValue(std::min(8u, v.getBitWidth() - i * 8), i * 8)), 2)
                              : "0x00");
        return true;
    }
    if (T->isPointerTy()) {
        std::string e;
        if (!pointerExpr(K, e, T->getPointerAddressSpace())) return false;
        out.push_back(e);
        out.push_back("(" + e + " >> 8)");
        return true;
    }
    if (auto *CE = dyn_cast<ConstantExpr>(K)) {
        if (CE->getOpcode() == Instruction::PtrToInt && size <= 2) {
            std::string e;
            Constant *P = CE->getOperand(0);
            if (!pointerExpr(P, e, P->getType()->getPointerAddressSpace())) return false;
            out.push_back(e);
            if (size == 2) out.push_back("(" + e + " >> 8)");
            return true;
        }
        return false;
    }
    if (auto *CDS = dyn_cast<ConstantDataSequential>(K)) {
        for (unsigned i = 0; i < CDS->getNumElements(); ++i)
            if (!serialize(CDS->getElementAsConstant(i), out)) return false;
        return true;
    }
    if (auto *ST = dyn_cast<StructType>(T)) {
        const StructLayout *SL = C.DL.getStructLayout(ST);
        size_t start = out.size();
        for (unsigned i = 0; i < ST->getNumElements(); ++i) {
            size_t want = start + SL->getElementOffset(i).getFixedValue();
            while (out.size() < want) out.push_back("0x00");
            if (!serialize(K->getAggregateElement(i), out)) return false;
        }
        while (out.size() < start + size) out.push_back("0x00");
        return true;
    }
    if (auto *AT = dyn_cast<ArrayType>(T)) {
        for (unsigned i = 0; i < AT->getNumElements(); ++i)
            if (!serialize(K->getAggregateElement(i), out)) return false;
        return true;
    }
    return false;
}

// Whether every use of V loads or stores at a constant offset from it, so
// the object can live in any space without a pointer to it existing.
static bool onlyFixedAccesses(const Value *V, unsigned &accesses) {
    for (const User *U : V->users()) {
        if (isa<LoadInst>(U)) {
            ++accesses;
        } else if (auto *S = dyn_cast<StoreInst>(U)) {
            if (S->getValueOperand() == V) return false;
            ++accesses;
        } else if (auto *CE = dyn_cast<ConstantExpr>(U)) {
            // Inference leaves volatile accesses on the generic pointer; a
            // constant conversion that only they use still pins the object.
            bool fixed = CE->getOpcode() == Instruction::AddrSpaceCast ||
                         (CE->getOpcode() == Instruction::GetElementPtr && cast<GEPOperator>(CE)->hasAllConstantIndices());
            if (!fixed || !onlyFixedAccesses(CE, accesses)) return false;
        } else {
            return false;
        }
    }
    return true;
}

// The function whose XRAM frame holds a local with a fixed address, or null
// if the object needs its own place: other functions may only see it through
// pointers they get while its function runs.
static llvm::Function *frameOwner(const GlobalVariable &GV) {
    if (!GV.hasAttribute(kAttrFrame) || !isa<UndefValue>(GV.getInitializer())) return nullptr;
    llvm::Function *F = GV.getParent()->getFunction(GV.getAttribute(kAttrFrame).getValueAsString());
    if (!F || F->isDeclaration()) return nullptr;
    std::vector<const User *> work(GV.user_begin(), GV.user_end());
    while (!work.empty()) {
        const User *U = work.back();
        work.pop_back();
        if (auto *I = dyn_cast<Instruction>(U)) {
            if (I->getFunction() != F) return nullptr;
        } else if (isa<ConstantExpr>(U)) {
            work.insert(work.end(), U->user_begin(), U->user_end());
        } else {
            return nullptr;
        }
    }
    return F;
}

bool Backend::placeGlobals() {
    bool ok = true;
    // Absolute objects are spelled by their C name (as SDCC does, and as
    // listing probes expect) unless another symbol or a different absolute
    // object has that name.
    std::map<std::string, std::set<std::pair<unsigned, unsigned>>> cnames;
    for (GlobalVariable &GV : M.globals())
        if (MDNode *at = GV.getMetadata(kMDAt))
            if (MDNode *cn = GV.getMetadata(kMDCName))
                cnames[cast<MDString>(cn->getOperand(0))->getString().str()].insert(
                    {GV.getAddressSpace(), unsigned(mdconst::extract<ConstantInt>(at->getOperand(0))->getZExtValue())});
    for (GlobalVariable &GV : M.globals()) {
        if (GV.getName().starts_with("llvm.")) continue;
        GlobalPlace p;
        p.size = unsigned(C.DL.getTypeAllocSize(GV.getValueType()).getFixedValue());
        p.sym = C.intern(C.asmName(GV));
        p.unit = GV.isDeclaration() ? "" : unitOf(GV);
        if (p.unit.empty() && !GV.isDeclaration()) {
            // Created by the optimizer (split or promoted objects): place it
            // with its first user, or in the program module.
            std::vector<const User *> work(GV.user_begin(), GV.user_end());
            while (!work.empty() && p.unit.empty()) {
                const User *U = work.back();
                work.pop_back();
                if (auto *I = dyn_cast<Instruction>(U)) p.unit = unitOf(*I->getFunction());
                else if (auto *G = dyn_cast<GlobalVariable>(U)) p.unit = unitOf(*G);
                else work.insert(work.end(), U->user_begin(), U->user_end());
            }
            if (p.unit.empty()) p.unit = programUnit();
        }
        unsigned as = GV.getAddressSpace();
        switch (as) {
        case AS_SFR: p.kind = GlobalPlace::Sfr; break;
        case AS_BIT: p.kind = GlobalPlace::Bit; break;
        case AS_DATA: p.kind = GlobalPlace::Data; break;
        case AS_IDATA: p.kind = GlobalPlace::Idata; break;
        case AS_XDATA: p.kind = GlobalPlace::Xram; break;
        case AS_CODE: p.kind = GlobalPlace::Code; break;
        case AS_GENERIC: p.kind = GV.isConstant() ? GlobalPlace::Code : GlobalPlace::Xram; break;
        default:
            C.error(where(GV), std::string("cannot place an object in ") + addrSpaceName(as));
            ok = false;
            continue;
        }
        bool promotedBit = false;
        if (p.kind == GlobalPlace::Xram && !GV.isDeclaration() && !GV.getMetadata(kMDAt) &&
            !GV.getMetadata(kAttrAsmRef)) {
            unsigned accesses = 0;
            if (onlyFixedAccesses(&GV, accesses) && accesses) {
                // A boolean that starts false costs one bit and no budget.
                if (opts.promoteData && GV.getValueType()->isIntegerTy(1) && GV.getInitializer()->isNullValue()) {
                    p.kind = GlobalPlace::Bit;
                    promotedBit = true;
                } else {
                    promotable_.push_back({GV.getName().str(), std::max(1u, p.size), accesses});
                    if (opts.promote.count(GV.getName().str())) p.kind = GlobalPlace::Data;
                }
            }
        }
        if (MDNode *at = GV.getMetadata(kMDAt)) {
            p.absolute = true;
            p.addr = unsigned(mdconst::extract<ConstantInt>(at->getOperand(0))->getZExtValue());
            if (MDNode *cn = GV.getMetadata(kMDCName)) {
                std::string cname = cast<MDString>(cn->getOperand(0))->getString().str();
                GlobalValue *other = M.getNamedValue(cname);
                if ((!other || other == &GV) && cnames[cname].size() == 1) p.sym = C.intern("_" + cname);
            }
            equates[C.sym(p.sym)] = p.addr;
            if (p.kind == GlobalPlace::Data || p.kind == GlobalPlace::Idata)
                for (unsigned i = 0; i < p.size && p.addr + i < kIramEnd; ++i) reserved[p.addr + i] = true;
            if (p.kind == GlobalPlace::Bit && p.addr < 0x80) reserved[0x20 + p.addr / 8] = true;
        } else if (GV.isDeclaration()) {
            C.error(where(GV), "undefined object '" + GV.getName().str() + "'");
            ok = false;
            continue;
        } else {
            p.initialized = !GV.getInitializer()->isNullValue() && !isa<UndefValue>(GV.getInitializer());
            if (llvm::Function *F = p.kind == GlobalPlace::Xram ? frameOwner(GV) : nullptr) {
                p.frame = true;
                p.addr = frameObjects_[F];
                frameObjects_[F] += p.size;
            }
            if (promotedBit) {
                bitVars.push_back(&GV);
            } else if (p.kind == GlobalPlace::Sfr || p.kind == GlobalPlace::Bit) {
                C.error(where(GV), "__sfr and __bit objects need an __at address");
                ok = false;
            }
            if (p.kind == GlobalPlace::Data) dataVars.push_back(&GV);
            if (p.kind == GlobalPlace::Idata) idataVars.push_back(&GV);
        }
        C.globals[&GV] = p;
    }
    // Bit memory has room for 128 booleans, less what absolute objects take.
    // The ones with most accesses get it and the rest stay in XRAM.
    size_t room = 0;
    for (unsigned a = 0x20; a < 0x30; ++a) room += reserved[a] ? 0 : 8;
    if (bitVars.size() > room) {
        std::stable_sort(bitVars.begin(), bitVars.end(),
                         [](auto *x, auto *y) { return x->getNumUses() > y->getNumUses(); });
        for (size_t i = room; i < bitVars.size(); ++i) C.globals.at(bitVars[i]).kind = GlobalPlace::Xram;
        bitVars.resize(room);
    }
    // C names of each unit's absolute objects, for its inline assembly.
    if (NamedMDNode *units = M.getNamedMetadata(kMDUnits))
        for (MDNode *u : units->operands()) {
            std::string unit = cast<MDString>(u->getOperand(0))->getString().str();
            for (const MDOperand &e : cast<MDNode>(u->getOperand(1))->operands()) {
                auto *rec = cast<MDNode>(e.get());
                std::string cname = "_" + cast<MDString>(rec->getOperand(0))->getString().str();
                if (auto *CI = mdconst::dyn_extract<ConstantInt>(rec->getOperand(2)))
                    unitEquates[unit][cname] = unsigned(CI->getZExtValue());
            }
        }
    layoutXram();
    return ok;
}

// The addresses the linker will give XRAM objects, which selection uses:
// XSEG from 0x0001 and XISEG behind it, each in the order of the units, and
// within a unit in that of the module. emitUnits follows the same order.
void Backend::layoutXram() {
    unitOrder.clear();
    std::map<std::string, std::vector<GlobalPlace *>> objects;
    std::set<std::string> seen;
    auto note = [&](const std::string &u) {
        if (seen.insert(u).second) unitOrder.push_back(u);
    };
    for (llvm::Function &F : M)
        if (!F.isDeclaration()) note(unitOf(F).empty() ? programUnit() : unitOf(F));
    for (GlobalVariable &GV : M.globals()) {
        auto it = C.globals.find(&GV);
        if (it == C.globals.end() || it->second.absolute || it->second.frame) continue;
        GlobalPlace &p = it->second;
        if (p.kind != GlobalPlace::Xram && p.kind != GlobalPlace::Code) continue;
        note(p.unit);
        if (p.kind == GlobalPlace::Xram) objects[p.unit].push_back(&p);
    }
    for (auto &F : M)
        for (auto &I : instructions(F))
            if (auto *call = dyn_cast<CallBase>(&I); call && call->isInlineAsm()) {
                StringRef text = cast<InlineAsm>(call->getCalledOperand())->getAsmString();
                handAreas |= text.contains_insensitive(".area") || text.contains_insensitive("cseg");
                handPaged |= text.contains_insensitive("acall") || text.contains_insensitive("ajmp");
            }
    // Try exchanging whole input files before assigning any addresses.
    // Keeping the contents together preserves each file's XINIT order.
    if (C.cpu->xpage && opts.peephole && !handPaged && objects.size() > 1 && opts.profileMap.empty()) {
        struct Object { unsigned size, weight; bool initialized; };
        std::vector<std::vector<Object>> units;
        std::vector<size_t> positions;
        std::map<const GlobalPlace *, unsigned> weights;
        for (auto &[g, p] : C.globals) {
            if (p.kind != GlobalPlace::Xram || p.frame || p.absolute || p.size > 256) continue;
            for (auto *user : g->users())
                if (auto *gep = dyn_cast<GetElementPtrInst>(user); gep && !gep->hasAllConstantIndices())
                    ++weights[&p];
        }
        size_t count = 0;
        for (size_t i = 0; i < unitOrder.size(); ++i) {
            auto it = objects.find(unitOrder[i]);
            if (it == objects.end()) continue;
            positions.push_back(i);
            units.emplace_back();
            for (auto *p : it->second)
                units.back().push_back({std::max(1u, p->size), weights[p], p->initialized});
            count += it->second.size();
        }
        // Each indexed access that stays on one page can omit the
        // carry into DPH. Swapping files adds no padding.
        auto crossings = [&] {
            unsigned addr = 1, cost = 0;
            for (bool init : {false, true})
                for (auto &unit : units)
                    for (auto obj : unit)
                        if (obj.initialized == init) {
                            if ((addr & 255) + obj.size > 256) cost += obj.weight;
                            addr += obj.size;
                        }
            return cost;
        };
        // Bounded best improvement. Prefer nearby swaps on ties to
        // disturb as little of the flash layout as possible.
        unsigned best = crossings();
        size_t budget = 2'000'000 / count;
        for (int pass = 0; pass < 4 && best && budget; ++pass) {
            size_t x = 0, y = 0;
            for (size_t span = 1; span < units.size() && best && budget; ++span)
                for (size_t i = 0; i + span < units.size() && best && budget; ++i) {
                    --budget;
                    size_t j = i + span;
                    std::swap(units[i], units[j]);
                    unsigned cost = crossings();
                    if (cost < best) best = cost, x = i, y = j;
                    std::swap(units[i], units[j]);
                }
            if (x == y) break;
            std::swap(units[x], units[y]);
            std::swap(unitOrder[positions[x]], unitOrder[positions[y]]);
        }
    }
    unsigned at = 1;
    for (bool initialized : {false, true})
        for (const std::string &u : unitOrder)
            for (GlobalPlace *p : objects[u])
                if (p->initialized == initialized) {
                    p->addr = at;
                    at += std::max(1u, p->size);
                }
}

// The bytes of XSEG and of XISEG.
std::pair<unsigned, unsigned> Backend::xramSizes() const {
    unsigned zeroed = 0, copied = 0;
    for (const auto &[GV, p] : C.globals)
        if (p.kind == GlobalPlace::Xram && !p.absolute && !p.frame)
            (p.initialized ? copied : zeroed) += std::max(1u, p.size);
    return {zeroed, copied};
}

// Whether the linker put every XRAM object where layoutXram expects it.
// Inline assembly that adds to XSEG or XISEG would move them.
bool Backend::checkXram() {
    std::map<std::string, unsigned> expected;
    for (const auto &[GV, p] : C.globals)
        if (p.kind == GlobalPlace::Xram && !p.absolute && !p.frame) expected[C.sym(p.sym)] = p.addr;
    for (const std::string &path : asmFiles) {
        auto buf = MemoryBuffer::getFile(StringRef(path).drop_back(4) + ".rst");
        if (!buf) {
            errs() << "mcc51: cannot read the listing of " << path << "\n";
            return false;
        }
        SmallVector<StringRef> rows;
        (*buf)->getBuffer().split(rows, '\n');
        for (StringRef r : rows) {
            // address, line number and label
            r = r.trim();
            if (!r.consume_back(":")) continue;
            auto it = expected.find(r.substr(r.find_last_of(" \t") + 1).str());
            unsigned at;
            if (it == expected.end() || r.substr(0, r.find(' ')).getAsInteger(16, at)) continue;
            if (at != it->second) {
                C.error("mcc51", "'" + it->first + "' is at XDATA " + hex(at) + " instead of " + hex(it->second) +
                                     "; inline assembly may not add to XSEG or XISEG");
                return false;
            }
            expected.erase(it);
        }
    }
    // The startup code clears and copies as many bytes as mcc51 put there.
    std::string map = StringRef(programAsm).drop_back(strlen("_crt0.asm")).str() + ".map";
    auto buf = MemoryBuffer::getFile(map);
    if (!buf) {
        errs() << "mcc51: cannot read " << map << "\n";
        return false;
    }
    auto [zeroed, copied] = xramSizes();
    std::map<StringRef, unsigned> sizes = {{"l_XSEG", zeroed}, {"l_XISEG", copied}, {"l_XINIT", copied}};
    SmallVector<StringRef> rows;
    (*buf)->getBuffer().split(rows, '\n');
    for (StringRef r : rows) {
        // value and symbol
        auto [value, symbol] = r.trim().split(' ');
        auto it = sizes.find(symbol.trim());
        unsigned size;
        if (it == sizes.end() || value.getAsInteger(16, size)) continue;
        if (size != it->second) {
            C.error("mcc51", it->first.drop_front(2).str() + " has " + std::to_string(size) + " bytes instead of " +
                                 std::to_string(it->second) + "; inline assembly may not add to it");
            return false;
        }
        sizes.erase(it);
    }
    if (!sizes.empty()) {
        errs() << "mcc51: " << map << " does not list " << sizes.begin()->first << "\n";
        return false;
    }
    return true;
}

bool Backend::selectAll() {
    bool ok = true;
    for (llvm::Function &F : M) {
        if (F.isDeclaration()) continue;
        FuncInfo fi;
        fi.F = &F;
        if (!selectFunction(C, F, fi.MF)) ok = false;
        index[&F] = int(funcs.size());
        funcs.push_back(std::move(fi));
    }
    if (!ok) return false;
    for (FuncInfo &fi : funcs) {
        mir::Function &MF = fi.MF;
        if (MF.bank) banks.insert(MF.bank);
        if (MF.bank && !MF.interrupt && !MF.naked) {
            C.error(where(*fi.F), "__using on a function that is neither an interrupt handler nor naked");
            ok = false;
        }
    }
    return ok;
}

// A per-interrupt clone exists to give the handler its own static frames.
// When neither copy nor anything they call has frame storage, and both run
// in bank 0, the handler can share the original: it saves the registers.
void Backend::mergeFramelessClones() {
    std::map<const llvm::Function *, bool> frameless;
    for (FuncInfo &fi : funcs)
        frameless[fi.F] = !fi.MF.numSlots && !fi.MF.xframeSize && !fi.MF.overflowArgs && !fi.MF.naked;
    for (bool changed = true; changed;) {
        changed = false;
        for (FuncInfo &fi : funcs) {
            if (!frameless[fi.F]) continue;
            for (llvm::Function *G : calleesOf(M, *fi.F))
                if (index.count(G) && !frameless[G]) {
                    frameless[fi.F] = false;
                    changed = true;
                    break;
                }
        }
    }
    std::map<int, int> replace; // clone index -> original index
    for (size_t i = 0; i < funcs.size(); ++i) {
        llvm::Function *F = funcs[i].F;
        if (!F->hasFnAttribute(kAttrCloneOf)) continue;
        llvm::Function *O = M.getFunction(F->getFnAttribute(kAttrCloneOf).getValueAsString());
        llvm::Function *H = M.getFunction(F->getFnAttribute(kAttrCloneFor).getValueAsString());
        if (!O || !index.count(O) || !H || !index.count(H)) continue;
        if (!frameless[F] || !frameless[O] || funcs[index[H]].MF.bank != 0) continue;
        // Callers of the clone keep values in the registers it leaves alone.
        if (funcs[index[O]].MF.clobbers & ~funcs[i].MF.clobbers) continue;
        replace[int(i)] = index[O];
    }
    if (replace.empty()) return;
    std::map<int, int> symMap;
    for (auto [c, o] : replace) symMap[C.intern(funcs[c].MF.name)] = C.intern(funcs[o].MF.name);
    for (FuncInfo &fi : funcs)
        for (auto &B : fi.MF.blocks)
            for (auto &I : B.insts)
                if (I.op == Op::LCALL && I.a.kind == Operand::Func)
                    if (auto it = symMap.find(I.a.sym); it != symMap.end()) I.a.sym = it->second;
    for (auto [c, o] : replace) {
        funcs[c].F->replaceAllUsesWith(funcs[o].F);
        funcs[c].F->eraseFromParent();
        funcs[c].F = nullptr;
    }
    std::vector<FuncInfo> kept;
    for (FuncInfo &fi : funcs)
        if (fi.F) kept.push_back(std::move(fi));
    funcs = std::move(kept);
    index.clear();
    for (size_t i = 0; i < funcs.size(); ++i) index[funcs[i].F] = int(i);
}

// Static frames hold one activation, and the frame overlay and stack bound
// need an acyclic graph. This is the graph they use, so it includes calls
// through pointers and from inline assembly.
bool Backend::rejectRecursion() {
    bool ok = true;
    std::vector<bool> reported(funcs.size(), false);
    for (size_t start = 0; start < funcs.size(); ++start) {
        if (reported[start]) continue;
        // The shortest way back to start, breadth first.
        std::vector<int> from(funcs.size(), -1), work{int(start)};
        int last = -1;
        for (size_t k = 0; k < work.size() && last < 0; ++k)
            for (int c : funcs[work[k]].callees) {
                if (c == int(start)) {
                    last = work[k];
                    break;
                }
                if (from[c] < 0) from[c] = work[k], work.push_back(c);
            }
        if (last < 0) continue;
        std::vector<int> cycle{int(start)};
        for (int f = last; f != int(start); f = from[f]) cycle.push_back(f);
        std::reverse(cycle.begin() + 1, cycle.end());
        cycle.push_back(int(start));
        std::string path;
        bool indirect = false;
        for (size_t k = 0; k < cycle.size(); ++k) {
            reported[cycle[k]] = true;
            path += (k ? " -> " : "") + funcs[cycle[k]].F->getName().str();
            if (k == 0) continue;
            llvm::Function *callee = funcs[cycle[k]].F;
            bool direct = false, pointer = false;
            for (Instruction &I : instructions(*funcs[cycle[k - 1]].F))
                if (auto *CB = dyn_cast<CallBase>(&I); CB && !CB->isInlineAsm()) {
                    if (CB->getCalledFunction() == callee) direct = true;
                    else if (!CB->getCalledFunction() && CB->getFunctionType() == callee->getFunctionType()) pointer = true;
                }
            indirect |= pointer && !direct;
        }
        C.error(where(*funcs[start].F),
                "recursive function '" + funcs[start].F->getName().str() +
                    "' needs a reentrant frame, which is not supported yet (" + path + ")" +
                    (indirect ? "; a call through a pointer may reach any function of its type whose address is taken" : ""));
        ok = false;
    }
    return ok;
}

bool Backend::buildCallGraph() {
    bool ok = true;
    std::map<std::string, int> byName;
    for (size_t i = 0; i < funcs.size(); ++i) byName[funcs[i].MF.name] = int(i);
    for (size_t i = 0; i < funcs.size(); ++i) {
        FuncInfo &fi = funcs[i];
        std::set<int> cs;
        for (llvm::Function *G : calleesOf(M, *fi.F))
            if (auto it = index.find(G); it != index.end()) cs.insert(it->second);
        // Calls and jumps from inline assembly. A jump to the function's own
        // start is a loop, so it adds no activation.
        auto callsItself = [](const std::string &text, const std::string &name) {
            AsmUse use = asmUse(text, name);
            return use.call || use.address;
        };
        for (auto &B : fi.MF.blocks)
            for (auto &I : B.insts)
                if (I.op == Op::ASM) {
                    for (const std::string &t : tokens(I.text))
                        if (auto it = byName.find(t); it != byName.end() && (it->second != int(i) || callsItself(I.text, t)))
                            cs.insert(it->second);
                    fi.ownStack = std::max(fi.ownStack, asmStack(I.text));
                }
        fi.callees.assign(cs.begin(), cs.end());
        for (int c : fi.callees) funcs[c].callers.push_back(int(i));
    }
    if (!rejectRecursion()) return false;
    if (llvm::Function *main = M.getFunction("main"); main && index.count(main)) {
        mainIdx = index[main];
        roots.push_back(mainIdx);
    }
    for (size_t i = 0; i < funcs.size(); ++i)
        if (funcs[i].MF.interrupt) roots.push_back(int(i));
    auto sharedOk = [&](int f) {
        const mir::Function &MF = funcs[f].MF;
        return !MF.numSlots && !MF.xframeSize && !MF.overflowArgs && !MF.naked;
    };
    for (int r : roots) {
        std::vector<int> work{r};
        while (!work.empty()) {
            int f = work.back();
            work.pop_back();
            if (funcs[f].root == r) continue;
            if (funcs[f].root >= 0 && sharedOk(f)) continue; // frameless, bank 0: shared
            if (funcs[f].root >= 0) {
                C.error(where(*funcs[f].F), "'" + funcs[f].F->getName().str() + "' is reachable from both '" +
                                                funcs[funcs[f].root].F->getName().str() + "' and '" +
                                                funcs[r].F->getName().str() + "'");
                ok = false;
                continue;
            }
            funcs[f].root = r;
            for (int c : funcs[f].callees) work.push_back(c);
        }
    }
    // Functions no root reaches (referenced only through data or assembly
    // in other functions' data) run on top of main's frames.
    for (size_t i = 0; i < funcs.size(); ++i)
        if (funcs[i].root < 0) {
            if (mainIdx < 0) {
                C.error(where(*funcs[i].F), "no main function");
                return false;
            }
            funcs[mainIdx].callees.push_back(int(i));
            funcs[i].callers.push_back(mainIdx);
            std::vector<int> work{int(i)};
            while (!work.empty()) {
                int f = work.back();
                work.pop_back();
                if (funcs[f].root >= 0) continue;
                funcs[f].root = mainIdx;
                for (int c : funcs[f].callees) work.push_back(c);
            }
        }
    // Code in a context runs in the context's register bank.
    for (FuncInfo &fi : funcs)
        if (!fi.MF.naked && fi.root >= 0) fi.MF.bank = funcs[fi.root].MF.bank;
    return ok;
}

std::vector<int> Backend::topoOrder() {
    // Callers before callees (the graph is acyclic).
    std::vector<int> order, state(funcs.size(), 0);
    std::function<void(int)> visit = [&](int f) {
        if (state[f]) return;
        state[f] = 1;
        for (int c : funcs[f].callees) visit(c);
        order.push_back(f);
    };
    for (size_t i = 0; i < funcs.size(); ++i) visit(int(i));
    std::reverse(order.begin(), order.end());
    return order;
}

// SH68F90 state beyond the registers, as bits of FuncInfo::special: a
// write to INSCON, a write to DPL1 or DPH1, and code that needs INSCON
// clear (instructions using DPTR, MUL and DIV). Assembly may use DPTR, but
// by the ABI leaves INSCON clear where interrupts may occur and DPTR1 alone.
constexpr mir::PhysMask kWritesInscon = mir::PhysMask(1) << 24, kWritesDptr1 = mir::PhysMask(1) << 25,
                        kNeedsPlain = mir::PhysMask(1) << 26;

// The special registers each function may change, itself or through its
// calls: A, B, DPL, DPH, and CY standing for all of PSW. A change of A
// changes the parity flag, so it counts as a change of PSW too. Interrupt
// handlers save exactly these.
void Backend::computeRegUse() {
    using namespace mcc51::mir;
    constexpr PhysMask kSpecial = bit(A) | bit(B) | bit(DPL) | bit(DPH) | bit(CY);
    constexpr PhysMask kUnknown = kSpecial | kNeedsPlain;
    std::map<int, const GlobalPlace *> places;
    for (const auto &[GV, p] : C.globals) places[p.sym] = &p;
    std::map<int, int> bySym;
    for (size_t i = 0; i < funcs.size(); ++i) bySym[C.intern(funcs[i].MF.name)] = int(i);
    auto direct = [&](unsigned addr) -> PhysMask {
        switch (addr) {
        case 0xe0: return bit(A) | bit(CY);
        case 0xf0: return bit(B);
        case 0x82: return bit(DPL);
        case 0x83: return bit(DPH);
        case 0xd0: return bit(CY);
        case 0x81: return kSpecial; // SP
        case kSfrDpl1: case kSfrDph1: return kWritesDptr1;
        case kSfrInscon: return kWritesInscon;
        default: return 0;
        }
    };
    auto written = [&](const Operand &o) -> PhysMask {
        switch (o.kind) {
        case Operand::Reg:
            if (o.value == A) return bit(A) | bit(CY);
            return o.value <= R7 ? 0 : bit(Phys(o.value)) & kSpecial;
        case Operand::Dptr: return bit(DPL) | bit(DPH);
        case Operand::Dir: return direct(unsigned(o.value));
        case Operand::Bit: return o.value >= 0x80 ? direct(unsigned(o.value) & 0xf8) : 0;
        case Operand::Sym:
        case Operand::BitSym: {
            auto it = places.find(o.sym);
            if (it == places.end()) return StringRef(C.sym(o.sym)).starts_with("__oa") ? 0 : kSpecial;
            const GlobalPlace &p = *it->second;
            unsigned addr = p.addr + unsigned(o.offset);
            if (p.kind == GlobalPlace::Sfr) return p.absolute ? direct(addr) : kSpecial;
            if (p.kind == GlobalPlace::Bit) return p.absolute && addr >= 0x80 ? direct(addr & 0xf8) : 0;
            return 0; // internal RAM
        }
        default: return 0; // memory through @Ri or @DPTR, immediates, labels
        }
    };
    std::vector<std::set<int>> calls(funcs.size());
    for (size_t f = 0; f < funcs.size(); ++f) {
        FuncInfo &fi = funcs[f];
        const mir::Function &MF = fi.MF;
        calls[f].insert(fi.callees.begin(), fi.callees.end());
        PhysMask m = 0;
        if (MF.naked) m = kUnknown;
        if (MF.critical) m |= bit(CY); // the epilogue leaves EA in C
        for (auto &Blk : MF.blocks)
            for (auto &I : Blk.insts) {
                switch (I.op) {
                case Op::ASM: case Op::TEXT: case Op::JTAB:
                    m |= kUnknown;
                    continue;
                case Op::LCALL: case Op::LJMP:
                    if (I.a.kind != Operand::Func) {
                        if (I.op == Op::LCALL) m |= kUnknown;
                        continue;
                    }
                    if (auto it = bySym.find(I.a.sym); it != bySym.end()) {
                        calls[f].insert(it->second); // its own mask joins below
                        continue;
                    }
                    // Assembly helpers: __mcc51_icall changes A, then its
                    // targets, which are among the callees, run.
                    m |= C.sym(I.a.sym) == "__mcc51_icall" ? bit(A) | bit(CY) : I.defs & kSpecial;
                    m |= kNeedsPlain; // helpers use DPTR and MUL
                    continue;
                case Op::ADD: case Op::ADDC: case Op::SUBB: case Op::CJNE: case Op::DA:
                    m |= bit(CY);
                    break;
                case Op::MUL: case Op::DIV:
                    m |= bit(A) | bit(B) | bit(CY) | kNeedsPlain;
                    break;
                case Op::MOVC: case Op::RL: case Op::RR: case Op::RLC: case Op::RRC: case Op::SWAP:
                    m |= bit(A) | bit(CY);
                    break;
                default: break;
                }
                m |= I.defs & kSpecial;
                for (const Operand *o : {&I.a, &I.b, &I.c})
                    if (o->kind == Operand::IndDptr || o->kind == Operand::AtADptr || o->kind == Operand::Dptr)
                        m |= kNeedsPlain;
                for (const Operand &o : I.dsts) m |= written(o);
                Roles r = roles(I);
                if (r.aDef) m |= written(I.a);
                if (r.bDef) m |= written(I.b);
            }
        fi.special = m;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t f = 0; f < funcs.size(); ++f)
            for (int c : calls[f])
                if (funcs[c].special & ~funcs[f].special) {
                    funcs[f].special |= funcs[c].special;
                    changed = true;
                }
    }
}

void Backend::insertFrameCode() {
    bool anyInscon = false; // some code changes INSCON, so handlers may meet DPS set
    for (const FuncInfo &fi : funcs) anyInscon |= (fi.special & kWritesInscon) != 0;
    for (FuncInfo &fi : funcs) {
        mir::Function &MF = fi.MF;
        if (MF.naked) continue;
        std::string pro, epi;
        if (MF.interrupt) {
            // Save what the handler and its calls change. Registers R0-R7
            // are those of bank 0, or the handler's own bank.
            using namespace mcc51::mir;
            PhysMask regs = MF.bank ? 0 : MF.clobbers & kAllR;
            PhysMask save = fi.special;
            if (MF.bank || regs) save |= bit(CY); // selecting the bank writes PSW
            // Code that may run with DPS set: the handler clears INSCON
            // first, so that DPL and DPH below are those of DPTR0 however
            // the core decodes them, and restores it last.
            if (anyInscon && (save & kNeedsPlain)) {
                pro += "\tpush\t" + hex(kSfrInscon, 2) + "\n\tmov\t" + hex(kSfrInscon, 2) + ",#0x00\n";
                epi = "\tpop\t" + hex(kSfrInscon, 2) + "\n";
                fi.ownStack += 1;
            }
            if (save & kWritesDptr1)
                for (unsigned r : {kSfrDpl1, kSfrDph1}) {
                    pro += "\tpush\t" + hex(r, 2) + "\n";
                    epi = "\tpop\t" + hex(r, 2) + "\n" + epi;
                    fi.ownStack += 1;
                }
            static const std::pair<Phys, const char *> kSaved[] = {
                {A, "acc"}, {B, "b"}, {DPL, "dpl"}, {DPH, "dph"}, {CY, "psw"}};
            for (auto [p, name] : kSaved)
                if (save & bit(p)) {
                    pro += std::string("\tpush\t") + name + "\n";
                    epi = std::string("\tpop\t") + name + "\n" + epi;
                    fi.ownStack += 1;
                }
            for (int r = 0; r < 8; ++r)
                if (regs & bit(Phys(r))) {
                    pro += "\tpush\t" + hex(unsigned(r), 2) + "\n";
                    epi = "\tpop\t" + hex(unsigned(r), 2) + "\n" + epi;
                    fi.ownStack += 1;
                }
            // The interrupted code may run on another bank: a __using
            // handler of lower priority, or assembly that selected one.
            if (MF.bank || regs) pro += "\tmov\tpsw,#" + hex(unsigned(MF.bank * 8), 2) + "\n";
        } else if (MF.critical) {
            pro = "\tmov\tc,0xaf\n\tclr\t0xaf\n\tpush\tpsw\n";
            epi = "\tpop\tpsw\n\tmov\t0xaf,c\n";
            fi.ownStack += 1;
        }
        if (pro.empty()) continue;
        auto &entry = MF.blocks.front().insts;
        Inst P(Op::TEXT);
        P.text = pro;
        entry.insert(entry.begin() + 1, P); // after the entry label
        for (auto &B : MF.blocks)
            for (size_t k = 0; k < B.insts.size(); ++k)
                if (B.insts[k].op == Op::RET || B.insts[k].op == Op::RETI) {
                    Inst E(Op::TEXT);
                    E.text = epi;
                    B.insts.insert(B.insts.begin() + k, E);
                    ++k;
                }
    }
}

bool Backend::layoutFrames() {
    bool ok = true;
    for (int b : banks)
        for (int r = 0; r < 8; ++r) reserved[b * 8 + r] = true;

    // __data objects, first fit in the directly addressable range.
    auto allocate = [&](unsigned size, unsigned from, unsigned end) -> int {
        for (unsigned a = from; a + size <= end; ++a) {
            bool fits = true;
            for (unsigned k = 0; k < size && fits; ++k) fits = !reserved[a + k];
            if (fits) {
                for (unsigned k = 0; k < size; ++k) reserved[a + k] = true;
                return int(a);
            }
        }
        return -1;
    };
    auto placeIram = [&](GlobalVariable *GV, unsigned end) {
        GlobalPlace &p = C.globals.at(GV);
        int a = allocate(std::max(1u, p.size), 0, end);
        if (a < 0) {
            C.error(where(*GV), "no room in internal RAM for '" + GV->getName().str() + "'");
            ok = false;
            return;
        }
        p.addr = unsigned(a);
        equates[C.sym(p.sym)] = p.addr;
        if (p.initialized) {
            std::vector<std::string> bytes;
            if (!serialize(GV->getInitializer(), bytes)) {
                C.error(where(*GV), "unsupported initializer");
                ok = false;
                return;
            }
            for (size_t k = 0; k < bytes.size(); ++k) iramInit.push_back({p.addr + unsigned(k), bytes[k]});
        }
    };
    // Promoted booleans: whole free bytes of the bit-addressable area.
    for (size_t i = 0, byte = 0x20; i < bitVars.size(); ++i) {
        if (i % 8 == 0) {
            while (byte < 0x30 && reserved[byte]) ++byte;
            if (byte == 0x30) {
                C.error(where(*bitVars[i]), "no room in bit memory for '" + bitVars[i]->getName().str() + "'");
                ok = false;
                break;
            }
            reserved[byte] = true;
        }
        GlobalPlace &p = C.globals.at(bitVars[i]);
        p.addr = unsigned((byte - 0x20) * 8 + i % 8);
        equates[C.sym(p.sym)] = p.addr;
        if (i % 8 == 7) ++byte;
    }
    for (GlobalVariable *GV : dataVars) placeIram(GV, kDirectEnd);

    // Static frames: overlay along the call graph, contexts disjoint.
    frameBase = 0;
    for (unsigned a = 0; a < kDirectEnd; ++a)
        if (reserved[a]) frameBase = a + 1;
    std::vector<int> order = topoOrder();
    std::map<int, unsigned> ctxSize, ctxXSize;
    for (int f : order) {
        FuncInfo &fi = funcs[f];
        unsigned off = 0, xoff = 0;
        for (int c : fi.callers) {
            off = std::max(off, funcs[c].frameOffset + funcs[c].MF.numSlots + funcs[c].MF.overflowArgs);
            xoff = std::max(xoff, funcs[c].xframeOffset + funcs[c].MF.xframeSize);
        }
        fi.frameOffset = off;
        fi.xframeOffset = xoff;
        ctxSize[fi.root] = std::max(ctxSize[fi.root], off + fi.MF.numSlots + fi.MF.overflowArgs);
        ctxXSize[fi.root] = std::max(ctxXSize[fi.root], xoff + fi.MF.xframeSize);
    }
    std::map<int, unsigned> ctxBase, ctxXBase;
    unsigned next = frameBase, xnext = 0;
    for (int r : roots) {
        ctxBase[r] = next;
        ctxXBase[r] = xnext;
        next += ctxSize[r];
        xnext += ctxXSize[r];
    }
    frameEnd = next;
    xovlSize = xnext;
    if (frameEnd > kDirectEnd) {
        std::string demoted;
        for (const std::string &n : opts.demote) demoted += (demoted.empty() ? "" : ", ") + n;
        C.error("mcc51", "static frames need " + std::to_string(frameEnd - frameBase) + " bytes from " +
                             hex(frameBase, 2) + ", past the direct RAM limit 0x80" +
                             (demoted.empty() ? "" : ", with the values of " + demoted + " in XRAM frames"));
        // Name the calls that make each context this large: from the
        // deepest frame end back through the caller that placed it.
        auto end = [&](int f) { return funcs[f].frameOffset + funcs[f].MF.numSlots + funcs[f].MF.overflowArgs; };
        for (int r : roots) {
            int f = -1;
            for (int g : order)
                if (funcs[g].root == r && (f < 0 || end(g) > end(f))) f = g;
            if (f < 0 || !end(f)) continue;
            std::vector<std::pair<int, unsigned>> chain;
            for (int g = f; g >= 0;) {
                chain.insert(chain.begin(), {g, end(g) - funcs[g].frameOffset});
                int up = -1;
                for (int c : funcs[g].callers)
                    if (funcs[g].frameOffset && end(c) == funcs[g].frameOffset) up = c;
                g = up;
            }
            std::string text;
            for (auto [g, n] : chain) text += " " + funcs[g].F->getName().str() + " (" + std::to_string(n) + ")";
            C.error("mcc51", "  " + std::to_string(end(f)) + " bytes for " + funcs[r].F->getName().str() + ":" + text);
            overflow_.push_back(std::move(chain));
        }
        ok = false;
    }
    for (FuncInfo &fi : funcs) {
        fi.MF.slotBase = ctxBase[fi.root] + fi.frameOffset;
        fi.MF.xframeBase = ctxXBase[fi.root] + fi.xframeOffset;
        if (fi.MF.overflowArgs) equates["__oa" + fi.MF.name] = fi.MF.slotBase + fi.MF.numSlots;
    }
    for (unsigned a = frameBase; a < std::min(frameEnd, kIramEnd); ++a) reserved[a] = true;

    // __idata objects anywhere in internal RAM, then the stack.
    for (GlobalVariable *GV : idataVars) placeIram(GV, kIramEnd);
    stackStart = 0;
    for (unsigned a = 0; a < kIramEnd; ++a)
        if (reserved[a]) stackStart = a + 1;

    stackNeed = worstStack();
    if (stackStart + stackNeed > kIramEnd) {
        C.error("mcc51", "stack needs up to " + std::to_string(stackNeed) + " bytes from " + hex(stackStart, 2) +
                             ", past the end of internal RAM");
        ok = false;
    }
    return ok;
}

// Whether main may return, itself or through a function it ends in a jump to.
// Inline assembly could contain a ret.
bool Backend::mainReturns() const {
    const llvm::Function &F = *funcs[mainIdx].F;
    if (funcs[mainIdx].MF.naked) return true;
    for (const BasicBlock &BB : F)
        for (const Instruction &I : BB) {
            if (isa<ReturnInst>(I)) return true;
            if (auto *call = dyn_cast<CallBase>(&I); call && call->isInlineAsm()) return true;
        }
    return false;
}

// Worst-case stack: the main line plus every handler nested once.
unsigned Backend::worstStack() {
    std::vector<int> order = topoOrder();
    std::map<int, int> bySym;
    for (size_t i = 0; i < funcs.size(); ++i) bySym[C.intern(funcs[i].MF.name)] = int(i);
    std::map<int, const Fragment *> fragment;
    // Alternate entries fall into the callee without another call.
    for (const Fragment &f : fragments) {
        if (f.before >= 0) bySym[f.sym] = f.before;
        else fragment[f.sym] = &f;
    }
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        FuncInfo &fi = funcs[*it];
        unsigned callees = 0;
        for (int c : fi.callees) callees = std::max(callees, funcs[c].depth);
        unsigned callDepth = fi.callees.empty() ? 0 : 2 + callees;
        // Calls from a fragment run on top of what was pushed to get there.
        auto inside = [&](const Fragment &f, unsigned pushed) {
            for (const Inst &J : f.MF.blocks.front().insts) {
                // The last one may be a jump, which adds nothing.
                if ((J.op != Op::LCALL && J.op != Op::LJMP) || J.a.kind != Operand::Func) continue;
                auto g = bySym.find(J.a.sym);
                // Of the runtime helpers, only the one for pointers calls back.
                unsigned below = g != bySym.end() ? funcs[g->second].depth
                                 : C.sym(J.a.sym) == "__mcc51_icall" ? callees : 0;
                callDepth = std::max(callDepth, pushed + (J.op == Op::LCALL ? 2 : 0) + below);
            }
        };
        for (auto &B : fi.MF.blocks)
            for (auto &I : B.insts) {
                if (I.op != Op::LCALL && I.op != Op::LJMP) continue;
                unsigned pushed = I.op == Op::LCALL ? 2 : 0;
                callDepth = std::max(callDepth, pushed);
                if (auto f = fragment.find(I.a.sym); f != fragment.end()) inside(*f->second, pushed);
            }
        for (const Fragment &f : fragments)
            if (f.runInto && f.after == *it) inside(f, 0);
        fi.depth = fi.ownStack + callDepth;
    }
    unsigned need = mainIdx >= 0 && mainReturns() ? 2 : 0;
    for (int r : roots) need += funcs[r].depth + (funcs[r].MF.interrupt ? 2 : 0);
    return need;
}

// XSEG, XISEG and XOVL follow each other from 0x0001. An __at object that
// shares bytes with them would silently alias another object.
bool Backend::checkAbsoluteXdata() {
    unsigned end = 1 + xovlSize;
    for (const auto &[GV, p] : C.globals)
        if (p.kind == GlobalPlace::Xram && !p.absolute && !p.frame) end += std::max(1u, p.size);
    bool ok = true;
    for (GlobalVariable &GV : M.globals()) {
        auto it = C.globals.find(&GV);
        if (it == C.globals.end() || it->second.kind != GlobalPlace::Xram || !it->second.absolute) continue;
        const GlobalPlace &p = it->second;
        if (p.addr >= end || p.addr + std::max(1u, p.size) <= 1) continue;
        C.error("mcc51", "'" + GV.getName().str() + "' at XDATA " + hex(p.addr) +
                             " overlaps the program's own storage at 0x0001-" + hex(end - 1));
        ok = false;
    }
    return ok;
}

// Free bytes behind the vector of a handler, an ljmp, or of none, a reti.
static unsigned gapSize(bool handler) { return handler ? 5 : 7; }

// Constants that fit between two vectors, and behind which vector each goes.
// The largest take the first gap with room.
std::map<const GlobalVariable *, int> Backend::fillGaps() const {
    std::set<int> handlers;
    for (const FuncInfo &fi : funcs)
        if (fi.MF.interrupt) handlers.insert(fi.MF.vector);
    std::vector<unsigned> room;
    if (!handlers.empty())
        for (int v = 0; v < *handlers.rbegin(); ++v) room.push_back(gapSize(handlers.count(v)));
    std::vector<std::pair<unsigned, const GlobalVariable *>> small;
    for (const GlobalVariable &GV : M.globals()) {
        auto it = C.globals.find(&GV);
        if (it == C.globals.end() || it->second.kind != GlobalPlace::Code || it->second.absolute) continue;
        if (it->second.size && it->second.size <= gapSize(false)) small.push_back({it->second.size, &GV});
    }
    std::stable_sort(small.begin(), small.end(), [](auto &a, auto &b) { return a.first > b.first; });
    std::map<const GlobalVariable *, int> place;
    for (auto [size, GV] : small)
        for (size_t v = 0; v < room.size(); ++v)
            if (size <= room[v]) {
                room[v] -= size;
                place[GV] = int(v);
                break;
            }
    return place;
}

static std::string codeArea(unsigned i) {
    return i ? "CSEG_" + std::to_string(i) : "CSEG";
}

bool Backend::emitUnits() {
    bool ok = true;
    asmFiles.clear();
    gaps.clear();
    const std::map<const GlobalVariable *, int> gapOf = fillGaps();
    movableUnits.clear();
    splittableUnits.clear();
    siteLines.clear();
    blockLines.clear();
    functionLines.clear();
    // Fragments follow the functions, by index.
    std::vector<mir::Function *> code;
    for (FuncInfo &fi : funcs) code.push_back(&fi.MF);
    for (Fragment &f : fragments) code.push_back(&f.MF);
    std::map<std::string, std::vector<int>> unitFuncs;
    std::map<std::string, std::vector<GlobalVariable *>> unitVars;
    for (size_t i = 0; i < funcs.size(); ++i) {
        std::string u = unitOf(*funcs[i].F);
        if (u.empty()) u = programUnit();
        for (size_t k = 0; k < fragments.size(); ++k)
            if (fragments[k].before == int(i)) unitFuncs[u].push_back(int(funcs.size() + k));
        unitFuncs[u].push_back(int(i));
        for (bool runInto : {true, false}) // that one directly behind
            for (size_t k = 0; k < fragments.size(); ++k)
                if (fragments[k].after == int(i) && fragments[k].runInto == runInto)
                    unitFuncs[u].push_back(int(funcs.size() + k));
    }
    for (GlobalVariable &GV : M.globals()) {
        auto it = C.globals.find(&GV);
        if (it == C.globals.end() || it->second.absolute || it->second.frame) continue;
        GlobalPlace::Kind k = it->second.kind;
        if (k != GlobalPlace::Xram && k != GlobalPlace::Code) continue;
        unitVars[it->second.unit].push_back(&GV);
    }

    for (const std::string &unit : unitOrder) {
        if (!unitFuncs.count(unit) && !unitVars.count(unit)) continue;
        std::string text, data;
        raw_string_ostream os(text), ds(data);
        std::set<int> syms;
        std::vector<std::string> globls;
        std::vector<std::pair<int, std::pair<std::string, int>>> sites; // line in text, from 0
        std::vector<std::pair<int, const BasicBlock *>> starts;
        std::vector<std::pair<int, FunctionLine>> labels;
        int textLines = 1;
        os << "\t.area CSEG (CODE)\n";
        bool movable = true;
        unsigned area = 0;
        const Fragment *previous = nullptr;
        for (int f : unitFuncs[unit]) {
            mir::Function &MF = *code[size_t(f)];
            if (MF.naked) movable = false;
            for (const auto &B : MF.blocks)
                for (const Inst &I : B.insts)
                    if (I.op == Op::ASM || I.op == Op::TEXT) movable = false;
            globls.push_back(MF.name);
            // Fragments in front of a function run into each other and
            // then into it. A function can run into one behind it.
            const Fragment *own = size_t(f) < funcs.size() ? nullptr : &fragments[size_t(f) - funcs.size()];
            bool runInto = (own && own->runInto) || (previous && previous->before >= 0);
            previous = own;
            // Move a function with all its entry points and trailing fragments.
            int group = !runInto && (!own || own->before >= 0) ? f : -1;
            if (auto it = codeAreas.find(group); it != codeAreas.end() && area != it->second) {
                area = it->second;
                os << "\t.area " << codeArea(area) << " (CODE)\n";
                ++textLines;
            }
            if (auto it = filler.find(MF.name); it != filler.end())
                for (unsigned left = it->second; left;) {
                    unsigned n = std::min(left, 8u);
                    os << "\t.byte 0xa5";
                    for (unsigned k = 1; k < n; ++k) os << ", 0xa5";
                    os << "\n";
                    ++textLines;
                    left -= n;
                }
            labels.push_back({textLines, {MF.name, !runInto, group}});
            std::vector<EmitSite> fs;
            BlockLines blocks;
            std::string body = emitFunctionBody(C, MF, syms, &fs, opts.profileMap.empty() ? nullptr : &blocks);
            for (auto [BB, line] : blocks) starts.push_back({textLines + 1 + line, BB});
            for (const EmitSite &s : fs) sites.push_back({textLines + 1 + s.line, {MF.name, s.key}});
            os << MF.name << ":\n" << body;
            textLines += 1 + int(std::count(body.begin(), body.end(), '\n'));
        }
        if (movable && !unitFuncs[unit].empty()) {
            splittableUnits.insert(unit + ".asm");
            if (!unitVars.count(unit)) movableUnits.insert(unit);
        }
        std::string cnst, xseg, xiseg, xinit;
        raw_string_ostream cs(cnst), xs(xseg), xis(xiseg), xin(xinit);
        for (GlobalVariable *GV : unitVars[unit]) {
            GlobalPlace &p = C.globals.at(GV);
            const std::string &name = C.sym(p.sym);
            auto gap = gapOf.find(GV);
            if (gap == gapOf.end()) globls.push_back(name);
            std::vector<std::string> bytes;
            bool needBytes = p.kind == GlobalPlace::Code || p.initialized;
            if (needBytes && !serialize(GV->getInitializer(), bytes)) {
                C.error(where(*GV), "unsupported initializer for '" + GV->getName().str() + "'");
                ok = false;
                continue;
            }
            auto dump = [&](raw_ostream &o) {
                for (size_t k = 0; k < bytes.size(); k += 8) {
                    o << "\t.byte ";
                    for (size_t j = k; j < std::min(bytes.size(), k + 8); ++j) o << (j > k ? ", " : "") << bytes[j];
                    o << "\n";
                }
            };
            if (gap != gapOf.end()) {
                Gap &g = gaps[gap->second];
                g.size += unsigned(bytes.size());
                raw_string_ostream gs(g.text);
                gs << "\t.globl " << name << "\n" << name << ":\n";
                dump(gs);
            } else if (p.kind == GlobalPlace::Code) {
                cs << name << ":\n";
                dump(cs);
                if (bytes.empty()) cs << "\t.ds 0\n";
            } else if (p.initialized) {
                xis << name << ":\n\t.ds " << p.size << "\n";
                xin << "__xinit_" << name << ":\n";
                dump(xin);
            } else {
                xs << name << ":\n\t.ds " << std::max(1u, p.size) << "\n";
            }
        }
        if (!cnst.empty()) ds << "\t.area CONST (CODE)\n" << cnst;
        if (!xseg.empty()) ds << "\t.area XSEG (XDATA)\n" << xseg;
        if (!xiseg.empty()) ds << "\t.area XISEG (XDATA)\n" << xiseg << "\t.area XINIT (CODE)\n" << xinit;

        std::string header;
        raw_string_ostream hs(header);
        hs << "; Generated by mcc51 from " << unit << "\n";
        hs << "\t.module " << sys::path::stem(unit) << "\n";
        for (const std::string &g : globls) hs << "\t.globl " << g << "\n";
        std::set<std::string> used = tokens(text + data);
        std::set<std::string> defined(globls.begin(), globls.end());
        std::map<std::string, unsigned> eq = equates;
        for (const auto &[name, addr] : unitEquates[unit])
            if (!defined.count(name)) eq.emplace(name, addr);
        for (const auto &[name, addr] : eq)
            if (used.count(name)) hs << name << "\t= " << hex(addr) << "\n";

        std::string path = unit + ".asm";
        int headerLines = int(std::count(header.begin(), header.end(), '\n'));
        for (auto &[line, key] : sites) siteLines[path][headerLines + line + 1] = key;
        for (auto [line, BB] : starts) blockLines[path][headerLines + line + 1] = BB;
        for (auto &[line, label] : labels) functionLines[path][headerLines + line + 1] = label;
        sys::fs::create_directories(sys::path::parent_path(path));
        if (!writeFile(path, header + text + data)) return false;
        asmFiles.push_back(path);
    }
    // A hand-written paged jump cannot be relaxed if a move splits
    // its source and target across pages.
    if (handPaged) splittableUnits.clear();
    return ok;
}

bool Backend::emitProgramModule() {
    std::string text;
    raw_string_ostream os(text);
    os << "; Generated by mcc51: program module with vectors, startup, overlays and helpers\n";
    os << "\t.module mcc51_program\n";
    os << "\t.globl __mcc51_start\n\t.globl __mcc51_xovl\n";
    // Absolute objects named by the initializers of internal RAM objects.
    std::set<std::string> named;
    for (auto &[addr, expr] : iramInit) named.merge(tokens(expr));
    for (const auto &[name, addr] : equates)
        if (named.count(name)) os << name << "\t= " << hex(addr) << "\n";
    // sdld concatenates contributions to each area in link order, and
    // places areas in the order of their first declaration.
    os << "\t.area HOME (CODE)\n\t.area CSEG (CODE)\n";
    unsigned lastArea = 0;
    for (auto [group, area] : codeAreas) lastArea = std::max(lastArea, area);
    for (unsigned i = 1; i <= lastArea; ++i) os << "\t.area " << codeArea(i) << " (CODE)\n";
    for (const char *area : {"CONST (CODE)", "XINIT (CODE)", "XSEG (XDATA)",
                             "XISEG (XDATA)", "XOVL (XDATA)"})
        os << "\t.area " << area << "\n";

    // Vectors at 0x0003 + 8n, with constants from emitUnits in between.
    std::map<int, std::string> vectors;
    for (FuncInfo &fi : funcs)
        if (fi.MF.interrupt) {
            if (vectors.count(fi.MF.vector)) {
                C.error(where(*fi.F), "interrupt " + std::to_string(fi.MF.vector) + " has two handlers");
                return false;
            }
            vectors[fi.MF.vector] = fi.MF.name;
        }
    os << "\t.area HOME (CODE)\n__mcc51_reset:\n\tljmp\t__mcc51_start\n";
    int maxVector = vectors.empty() ? -1 : vectors.rbegin()->first;
    for (int v = 0; v <= maxVector; ++v) {
        auto it = vectors.find(v);
        bool handler = it != vectors.end();
        os << (handler ? "\tljmp\t" + it->second : "\treti") << "\n";
        if (v == maxVector) break;
        os << gaps[v].text;
        if (unsigned rest = gapSize(handler) - gaps[v].size) os << "\t.ds " << rest << "\n";
    }

    os << "__mcc51_start:\n";
    os << "\tmov\tsp,#" << hex(stackStart - 1, 2) << "\n";
    // Code for the profile expects INSCON in its reset state, whatever
    // started the application left there.
    if (C.cpu->dualDptr) os << "\tmov\t" << hex(kSfrInscon, 2) << ",#0x00\n";
    // Clear internal RAM above R0, which leaves A zero, then XSEG; copy XINIT
    // to XISEG. checkXram makes sure that the areas have these sizes.
    os << "\tmov\tr0,#0xff\n\tclr\ta\n00001$:\n\tmov\t@r0,a\n\tdjnz\tr0,00001$\n";
    auto [zeroed, copied] = xramSizes();
    // Counts n in R7, and in R6 how often R7 runs out.
    auto count = [&](unsigned n) {
        os << "\tmov\tr7,#" << hex(n & 0xff, 2) << "\n";
        if (n > 256) os << "\tmov\tr6,#" << hex((n + 255) / 256, 2) << "\n";
    };
    auto repeat = [&](unsigned n, const char *label) {
        os << "\tdjnz\tr7," << label << "\n";
        if (n > 256) os << "\tdjnz\tr6," << label << "\n";
    };
    if (zeroed) {
        os << "\tmov\tdptr,#s_XSEG\n";
        count(zeroed);
        os << "00002$:\n\tmovx\t@dptr,a\n\tinc\tdptr\n";
        repeat(zeroed, "00002$");
    }
    if (copied && C.cpu->dualDptr) {
        os << "\tmov\tdptr,#s_XINIT\n";
        os << "\tmov\t" << hex(kSfrDpl1, 2) << ",#s_XISEG\n";
        os << "\tmov\t" << hex(kSfrDph1, 2) << ",#(s_XISEG >> 8)\n";
        count(copied);
        std::string inscon = hex(kSfrInscon, 2);
        os << "00003$:\n\tclr\ta\n\tmovc\ta,@a+dptr\n\tinc\tdptr\n";
        os << "\tinc\t" << inscon << "\n\tmovx\t@dptr,a\n\tinc\tdptr\n\tdec\t" << inscon << "\n";
        repeat(copied, "00003$");
    } else if (copied) {
        os << "\tmov\tr2,#s_XINIT\n\tmov\tr3,#(s_XINIT >> 8)\n";
        os << "\tmov\tr4,#s_XISEG\n\tmov\tr5,#(s_XISEG >> 8)\n";
        count(copied);
        os << "00003$:\n\tmov\tdpl,r2\n\tmov\tdph,r3\n\tclr\ta\n\tmovc\ta,@a+dptr\n\tinc\tdptr\n";
        os << "\tmov\tr2,dpl\n\tmov\tr3,dph\n\tmov\tdpl,r4\n\tmov\tdph,r5\n\tmovx\t@dptr,a\n\tinc\tdptr\n";
        os << "\tmov\tr4,dpl\n\tmov\tr5,dph\n";
        repeat(copied, "00003$");
    }
    unsigned r0 = 0;
    for (auto &[addr, expr] : iramInit) {
        if (addr < 0x80) {
            os << "\tmov\t" << hex(addr, 2) << ",#" << expr << "\n";
            continue;
        }
        // Up here a direct address is a special function register.
        if (r0 && addr == r0 + 1)
            os << "\tinc\tr0\n";
        else
            os << "\tmov\tr0,#" << hex(addr, 2) << "\n";
        os << "\tmov\t@r0,#" << expr << "\n";
        r0 = addr;
    }
    if (mainIdx >= 0) os << (mainReturns() ? "\tlcall\t" : "\tljmp\t") << funcs[mainIdx].MF.name << "\n";
    if (mainIdx < 0 || mainReturns()) os << "00004$:\n\tsjmp\t00004$\n";

    // Helpers.
    os << "\t.area CSEG (CODE)\n";
    for (const std::string &h : C.helpers) {
        os << "\t.globl " << h << "\n" << h << ":\n";
        if (h == "__mcc51_gget") {
            // A := *(generic DPTR). Clobbers A, C. DPTR unchanged.
            os << R"(	mov	a,dph
	add	a,#0x40
	jc	00011$
	clr	a
	movc	a,@a+dptr
	ret
00011$:
	mov	dph,a
	movx	a,@dptr
	xch	a,dph
	add	a,#0xc0
	xch	a,dph
	ret
)";
        } else if (h == "__mcc51_gput") {
            // *(generic DPTR) := A, ignored for CODE. Clobbers A, C.
            os << R"(	xch	a,dph
	add	a,#0x40
	jnc	00012$
	xch	a,dph
	movx	@dptr,a
	mov	a,dph
	add	a,#0xc0
	mov	dph,a
	ret
00012$:
	add	a,#0xc0
	xch	a,dph
	ret
)";
        } else if (h == "__mcc51_masks") {
            os << "\t.byte 0,0,0,0,0,0,0,0\n\t.byte 1,2,4,8,16,32,64,128\n\t.byte 0,0,0,0,0,0,0,0\n";
        } else if (h == "__mcc51_icall") {
            os << "\tclr\ta\n\tjmp\t@a+dptr\n";
        } else {
            C.error("mcc51", "runtime helper " + h + " is not implemented yet");
            return false;
        }
    }

    os << "\t.area XOVL (XDATA)\n__mcc51_xovl:\n\t.ds " << xovlSize << "\n";
    for (FuncInfo &fi : funcs)
        if (fi.MF.xframeSize) {
            std::string sym = "__xf" + fi.MF.name;
            os << "\t.globl " << sym << "\n" << sym << "\t= __mcc51_xovl + " << hex(fi.MF.xframeBase) << "\n";
        }
    for (GlobalVariable &GV : M.globals()) {
        auto it = C.globals.find(&GV);
        if (it == C.globals.end() || !it->second.frame) continue;
        const std::string &sym = C.sym(it->second.sym);
        llvm::Function *F = M.getFunction(GV.getAttribute(kAttrFrame).getValueAsString());
        os << "\t.globl " << sym << "\n"
           << sym << "\t= __mcc51_xovl + " << hex(funcs[index.at(F)].MF.xframeBase + it->second.addr) << "\n";
    }

    std::string base = opts.output;
    if (StringRef(base).ends_with(".hex")) base.resize(base.size() - 4);
    programAsm = base + "_crt0.asm";
    if (auto dir = sys::path::parent_path(programAsm); !dir.empty()) sys::fs::create_directories(dir);
    if (!writeFile(programAsm, text)) return false;
    return true;
}

int runTool(const std::string &tool, const std::vector<std::string> &args, bool verbose,
            const std::string &capture = "") {
    auto path = sys::findProgramByName(tool);
    if (!path) {
        errs() << "mcc51: cannot find " << tool << "\n";
        return -1;
    }
    std::vector<StringRef> argv{*path};
    for (auto &a : args) argv.push_back(a);
    if (verbose) {
        for (auto &a : argv) errs() << a << " ";
        errs() << "\n";
    }
    std::optional<StringRef> redirects[3];
    if (!capture.empty()) redirects[1] = redirects[2] = StringRef(capture);
    std::string msg;
    int rc = sys::ExecuteAndWait(*path, argv, std::nullopt,
                                 capture.empty() ? ArrayRef<std::optional<StringRef>>{}
                                                 : ArrayRef<std::optional<StringRef>>(redirects),
                                 0, 0, &msg);
    if (rc < 0) errs() << "mcc51: " << tool << ": " << msg << "\n";
    return rc;
}

int Backend::assembleAndLink(bool pageErrorsOk) {
    linked.clear();
    std::vector<std::string> rels;
    std::vector<std::string> all{programAsm};
    all.insert(all.end(), asmFiles.begin(), asmFiles.end());
    for (const std::string &a : all) {
        std::string rel = a.substr(0, a.size() - 4) + ".rel";
        if (runTool(opts.sdas, {"-plosgffw", rel, a}, opts.verbose) != 0) {
            errs() << "mcc51: assembling " << a << " failed\n";
            return -1;
        }
        rels.push_back(rel);
        linked.push_back({a, rel});
    }
    std::string base = opts.output;
    if (StringRef(base).ends_with(".hex")) base.resize(base.size() - 4);
    std::string lk = base + ".lk";
    std::string script;
    raw_string_ostream ls(script);
    ls << "-muwx\n-i " << base << ".hex\n-M\n";
    ls << "-X " << hex(opts.xramSize) << "\n-C " << hex(opts.codeSize) << "\n";
    ls << "-b HOME = 0x0000\n-b XSEG = 0x0001\n";
    for (auto &r : rels) ls << r << "\n";
    ls << "-e\n";
    if (!writeFile(lk, script)) return -1;
    std::string log = base + ".ldlog";
    sys::fs::remove(log); // redirection does not truncate an existing file
    int rc = runTool(opts.sdld, {"-nf", lk}, opts.verbose, log);
    auto buf = MemoryBuffer::getFile(log);
    bool warned = false, paged = false;
    if (buf) {
        StringRef out = (*buf)->getBuffer();
        // Page errors are expected while acall and ajmp sites settle.
        SmallVector<StringRef> lines;
        out.split(lines, '\n');
        std::string other;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].contains("2K Page relocation error")) {
                paged = true;
                while (i + 1 < lines.size() && lines[i + 1].starts_with(" ")) ++i; // its detail lines
                continue;
            }
            other += lines[i].str() + "\n";
        }
        if (!pageErrorsOk) other = out.str();
        if (!StringRef(other).trim().empty()) errs() << other;
        warned = out.contains("Undefined") || out.contains("ERROR") || out.contains("overlap") ||
                 out.contains("Insufficient") || (paged && !pageErrorsOk);
        if (StringRef(other).contains("Warning")) warned = true;
    }
    if (paged && pageErrorsOk && !warned) return 1;
    if (rc != 0 || warned) {
        errs() << "mcc51: linking " << opts.output << " failed\n";
        return -1;
    }
    // sdld always writes Intel HEX as .ihx.
    if (base + ".ihx" != opts.output) {
        if (auto ec = sys::fs::rename(base + ".ihx", opts.output)) {
            errs() << "mcc51: cannot rename " << base << ".ihx: " << ec.message() << "\n";
            return -1;
        }
    }
    return 0;
}

// An instruction in a listing sdld relocated.
struct ListedInst {
    unsigned at;
    std::vector<unsigned> bytes;
    int line;       // of the assembly file, from 1
    bool pageError; // sdld writes the error before the row it relocates
};

// The instructions of an assembly file at their final addresses.
static std::optional<std::vector<ListedInst>> readListing(StringRef asmFile) {
    // At line 10000 the number directly follows the cycle count, e.g. [12]10000.
    static const std::regex row(R"(^\s+([0-9A-F]{4,8})\s+((?:[0-9A-F]{2}\s)+)\s*\[\s*\d+\]\s*(\d+)\s)");
    auto buf = MemoryBuffer::getFile(asmFile.drop_back(4) + ".rst");
    if (!buf) {
        errs() << "mcc51: cannot read the listing of " << asmFile << "\n";
        return std::nullopt;
    }
    std::vector<ListedInst> result;
    bool pageError = false;
    for (StringRef rest = (*buf)->getBuffer(), line; !rest.empty();) {
        std::tie(line, rest) = rest.split('\n');
        std::cmatch m;
        if (std::regex_search(line.begin(), line.end(), m, row)) {
            ListedInst I{unsigned(std::stoul(m[1].str(), nullptr, 16)), {}, std::stoi(m[3].str()), pageError};
            std::istringstream bytes(m[2].str());
            for (std::string x; bytes >> x;) I.bytes.push_back(unsigned(std::stoul(x, nullptr, 16)));
            result.push_back(std::move(I));
        }
        pageError = line.contains("2K Page relocation error");
    }
    return result;
}

// The functions with their hashes, the block to count passes of main's loop
// by, and where each block with a name starts.
bool Backend::writeProfileMap() {
    std::string text;
    raw_string_ostream os(text);
    std::map<std::string, std::set<std::string>> hashes;
    for (const auto &[id, S] : opts.sources->all()) hashes[S.name].insert(S.hash);
    for (const auto &[name, all] : hashes)
        for (const std::string &hash : all) os << "function " << name << " " << hash << "\n";
    std::map<const BasicBlock *, std::string> at;
    for (const auto &[path, lines] : blockLines) {
        auto listing = readListing(path);
        if (!listing) return false;
        for (const ListedInst &I : *listing)
            if (auto it = lines.find(I.line); it != lines.end())
                at.try_emplace(it->second, utohexstr(I.at, false, 6));
    }
    // A header without code of its own goes on to one block.
    const BasicBlock *pass = passBlock;
    std::set<const BasicBlock *> seen;
    while (pass && !at.count(pass)) pass = seen.insert(pass).second ? pass->getSingleSuccessor() : nullptr;
    if (!pass) {
        errs() << "mcc51: --profile-map: no code to count passes of main by\n";
        return false;
    }
    os << "pass " << at[pass] << "\n";
    std::map<std::string, std::string> named; // for a fixed order
    for (const auto &[BB, name] : nameBlocks(M, *opts.sources))
        if (at.count(BB)) named[name] = at[BB];
    for (const auto &[name, address] : named) os << "block " << address << " " << name << "\n";
    return writeFile(opts.profileMap, text);
}

// Whether a short call or jump does not reach its target. The CPU takes the
// page of the next instruction. sdld checks the page of this one, and they
// differ at the end of a page.
static bool outOfPage(unsigned at, const std::vector<unsigned> &bytes, bool pageError) {
    return pageError || (bytes.size() == 2 && (at & 0x7ff) >= 0x7fe);
}

// A trial order of contiguous pieces of code (files or function groups).
// Both ends of every call and jump are offsets in their respective pieces.
// The extra entry in pos keeps addresses outside these pieces fixed.
struct PageOrder {
    struct Point { int piece, offset; };
    std::vector<std::pair<Point, Point>> edges;
    std::vector<int> base, order, pos;

    explicit PageOrder(std::vector<int> starts) : base(std::move(starts)), pos(base.size()) {
        for (int i = 0; i + 1 < int(base.size()); ++i) order.push_back(i);
    }

    Point locate(int x) const {
        int i = int(std::upper_bound(base.begin(), base.end(), x) - base.begin()) - 1;
        int n = int(order.size());
        return i < 0 || i == n ? Point{n, x} : Point{i, x - base[i]};
    }

    int address(Point p) const { return pos[p.piece] + p.offset; }

    bool fits(size_t i) const {
        auto [a, b] = edges[i];
        unsigned from = address(a), to = address(b);
        return from / 2048 == to / 2048 && (from + 2) / 2048 == to / 2048;
    }

    int score() {
        int at = base.front(), count = 0;
        for (int u : order) {
            pos[u] = at;
            at += base[u + 1] - base[u];
        }
        for (size_t i = 0; i < edges.size(); ++i) count += fits(i);
        return count;
    }

    void moveFiles(const std::vector<std::string> &units, const std::set<std::string> &movable) {
        // Try each insertion point, preferring the existing order on
        // ties. Bound the total search even for many tiny input files.
        int best = score();
        size_t budget = 32'000'000 / (edges.size() + units.size());
        for (int pass = 0; pass < 4; ++pass) {
            int old = best;
            for (int u = 0; u < int(order.size()) && budget >= units.size(); ++u) {
                if (!movable.count(units[u]) || base[u] == base[u + 1]) continue;
                budget -= units.size();
                auto it = std::find(order.begin(), order.end(), u);
                int dest = int(it - order.begin());
                std::rotate(it, it + 1, order.end());
                for (int k = int(order.size()) - 1; k >= 0; --k) {
                    int s = score();
                    if (s > best) best = s, dest = k;
                    if (k) std::swap(order[k], order[k - 1]);
                }
                std::rotate(order.begin(), order.begin() + 1, order.begin() + dest + 1);
            }
            if (old == best) break;
        }
        score(); // update pos for the winning order
    }

    // Swapping two function groups also shifts every group in between
    // by their size difference. Score the whole layout, including jumps
    // internal to a group that straddles a page. Bound work to two
    // sweeps and cap the number of edge and position evaluations.
    bool swapGroups(const std::vector<int> &slots) {
        int initial = score(), best = initial;
        size_t budget = 800'000'000 / (edges.size() + order.size());
        for (int pass = 0; pass < 2; ++pass) {
            int old = best;
            for (int i : slots) {
                if (budget < slots.size()) break;
                budget -= slots.size();
                int dest = i;
                for (int j : slots) {
                    if (j == i) continue;
                    std::swap(order[i], order[j]);
                    int s = score();
                    if (s > best) best = s, dest = j;
                    std::swap(order[i], order[j]);
                }
                std::swap(order[i], order[dest]);
            }
            if (old == best) break;
        }
        return score() > initial;
    }
};

// Plan once, from the all-long link. Estimate where each instruction
// will land after the first round of shortening. Later rounds check
// actual addresses as usual, including sites straddling a page boundary.
struct PageLayout {
    using Key = std::pair<std::string, int>;
    struct Site {
        unsigned at, target;
        Key key;
    };
    std::map<std::string, unsigned> starts;
    unsigned end = 0;
    std::vector<Site> sites;
    struct Group {
        unsigned at;
        int id;
        bool movable;
    };
    std::map<std::string, std::vector<Group>> groups;

    void pack(std::vector<std::string> &units, const std::set<std::string> &movable, std::set<Key> &grow,
              std::map<int, unsigned> &areas) {
        if (sites.empty()) return;
        std::vector<unsigned> cuts;
        for (const Site &s : sites)
            if (grow.count(s.key)) cuts.push_back(s.at);
        std::sort(cuts.begin(), cuts.end());
        auto address = [&](unsigned x) {
            return int(x) - int(std::lower_bound(cuts.begin(), cuts.end(), x) - cuts.begin());
        };

        // Include data-only units with zero code size so the relative
        // order of XSEG, XISEG, XINIT and CONST never changes.
        int n = int(units.size());
        std::vector<int> base(n + 1);
        base[n] = address(end);
        for (int i = n - 1; i >= 0; --i) {
            auto it = starts.find(units[i] + ".asm");
            base[i] = it == starts.end() ? base[i + 1] : address(it->second);
            if (base[i] > base[i + 1]) return;
        }
        if (base.front() / 2048 == base.back() / 2048) return;
        PageOrder files(std::move(base));
        for (const Site &s : sites)
            files.edges.emplace_back(files.locate(address(s.at)), files.locate(address(s.target)));
        files.moveFiles(units, movable);

        auto selectSites = [&](const PageOrder &layout) {
            grow.clear();
            for (size_t i = 0; i < sites.size(); ++i)
                if (layout.fits(i)) grow.insert(sites[i].key);
        };
        auto original = units;
        for (int i = 0; i < n; ++i) units[i] = original[files.order[i]];
        if (original != units) selectSites(files);

        // Refine the winning file order. A file with inline assembly
        // contributes a single fixed group. Data stays in its own area.
        std::vector<int> boundaries, ids, slots;
        for (int u : files.order) {
            if (files.base[u] == files.base[u + 1]) continue;
            const auto &file = groups[original[u] + ".asm"];
            if (file.empty() || address(file.front().at) != files.base[u]) return;
            for (auto g : file) {
                if (g.movable) slots.push_back(int(ids.size()));
                ids.push_back(g.id);
                boundaries.push_back(files.pos[u] + address(g.at) - files.base[u]);
            }
        }
        boundaries.push_back(files.base.back());
        if (slots.size() < 2 || !std::is_sorted(boundaries.begin(), boundaries.end())) return;
        PageOrder functions(std::move(boundaries));
        for (auto [a, b] : files.edges)
            functions.edges.emplace_back(functions.locate(files.address(a)), functions.locate(files.address(b)));
        if (!functions.swapGroups(slots)) return;

        // Each increasing run already has the desired order in the input
        // files. Start a new linker area only at a reversal. Leave room
        // for the standard areas in the startup module.
        int last = -1;
        unsigned area = 0;
        for (int i : functions.order) {
            if (i < last && ++area > 240) {
                areas.clear();
                return;
            }
            areas[ids[i]] = area;
            last = i;
        }
        selectSites(functions);
    }
};

// Calls and long jumps whose target shares the 2 KiB page of the next
// instruction can use acall and ajmp, a byte shorter. Only the linker knows
// final addresses, so link with long forms, read each site's address and
// target from the relocated listings, link again with the in-page sites
// shortened, and demote every site sdld reports as out of page. Demotion
// grows the code and may push other sites out, so repeat; sites are added
// only in the first rounds, which makes the set shrink afterwards.
bool Backend::relaxPagedSites() {
    int last = 0; // the long-form link before the first round was clean
    for (int round = 1;; ++round) {
        std::set<std::pair<std::string, int>> grow, bad;
        PageLayout layout;
        bool plan = round == 1 && asmFiles.size() > 1 && !splittableUnits.empty() && opts.profileMap.empty();
        for (const auto &path : asmFiles) {
            if (!plan && !siteLines.count(path)) continue;
            const auto &lines = siteLines[path];
            auto listing = readListing(path);
            if (!listing) return false;
            const auto &labels = functionLines[path];
            auto next = labels.begin();
            bool split = !handAreas && splittableUnits.count(path);
            for (const auto &[at, b, line, pageError] : *listing) {
                if (plan) {
                    for (; next != labels.end() && next->first <= line; ++next)
                        if (next->second.group >= 0 && (split || layout.groups[path].empty()))
                            layout.groups[path].push_back({at, next->second.group, split});
                    // The first and last instructions suffice to estimate
                    // unit extents.
                    layout.starts.try_emplace(path, at);
                    layout.end = at + unsigned(b.size());
                }
                auto it = lines.find(line);
                if (it == lines.end()) continue;
                if (outOfPage(at, b, pageError)) {
                    bad.insert(it->second);
                    continue;
                }
                if (b.size() != 3 || (b[0] != 0x02 && b[0] != 0x12)) continue; // already short
                unsigned target = b[1] << 8 | b[2];
                if (plan) layout.sites.push_back({at, target, it->second});
                if (((at + 2) & 0xf800) == (target & 0xf800)) grow.insert(it->second);
            }
        }
        if (plan) {
            layout.pack(unitOrder, movableUnits, grow, codeAreas);
            if (!codeAreas.empty() && !emitProgramModule()) return false;
        }
        bool changed = false;
        for (auto &k : bad) changed |= C.shortSites.erase(k) != 0;
        if (round <= 2)
            for (auto &k : grow) changed |= C.shortSites.insert(k).second;
        if (!changed) {
            if (last != 0) errs() << "mcc51: 2 KiB page errors outside the call and jump sites\n";
            return last == 0;
        }
        if (!emitUnits() || C.errors) return false;
        last = assembleAndLink(true);
        if (last < 0) return false;
    }
}

// Keep MOVX out of the addresses where the CPU may fail to run it. Filler in
// front of the function that has one there moves it on; the filler never
// runs. This moves all later code too, so go through the gaps in order, and
// give up short jumps that then miss their page.
bool Backend::keepMovxGaps() {
    struct Placed {
        std::string name;
        bool fillable;
        unsigned at;
        std::vector<unsigned> movx;
    };
    auto isMovx = [](unsigned op) { return (op & 0xec) == 0xe0 && (op & 3) != 1; };
    auto inGap = [](unsigned at) {
        unsigned offset = at % kMovxGapEvery;
        return offset >= kMovxGapFirst && offset <= kMovxGapLast;
    };
    int last = 0;
    for (int round = 1; round <= 64; ++round) {
        std::vector<Placed> placed;
        std::vector<std::pair<unsigned, std::pair<std::string, int>>> bad;
        for (const auto &path : asmFiles) {
            auto listing = readListing(path);
            if (!listing) return false;
            const auto &sites = siteLines[path];
            const auto &labels = functionLines[path];
            auto next = labels.begin();
            for (const ListedInst &I : *listing) {
                for (; next != labels.end() && next->first <= I.line; ++next)
                    placed.push_back({next->second.name, next->second.fillable, I.at, {}});
                if (auto it = sites.find(I.line); it != sites.end() && outOfPage(I.at, I.bytes, I.pageError))
                    bad.push_back({I.at, it->second});
                if (isMovx(I.bytes[0]) && !placed.empty()) placed.back().movx.push_back(I.at);
            }
        }
        // Linker areas can interleave the listings. Insert filler in
        // address order, keeping equal-address entry labels together.
        if (!codeAreas.empty())
            std::stable_sort(placed.begin(), placed.end(), [](const Placed &a, const Placed &b) { return a.at < b.at; });
        // Where an address will be, with a byte more for each long jump.
        std::sort(bad.begin(), bad.end());
        auto moved = [&](unsigned at) {
            return at + unsigned(std::lower_bound(bad.begin(), bad.end(), std::pair{at, std::pair<std::string, int>{}}) -
                                 bad.begin());
        };
        for (Placed &p : placed) {
            p.at = moved(p.at);
            for (unsigned &m : p.movx) m = moved(m);
        }
        bool changed = false;
        for (auto &[at, site] : bad) changed |= C.shortSites.erase(site) != 0;
        for (size_t i = 0; i < placed.size(); ++i) {
            if (std::none_of(placed[i].movx.begin(), placed[i].movx.end(), inGap)) continue;
            if (handPaged) {
                errs() << "mcc51: warning: movx in " << placed[i].name << " is at an address where it may fail; "
                       << "acall or ajmp in inline assembly keeps mcc51 from moving it\n";
                continue;
            }
            size_t from = i;
            while (from && !placed[from].fillable) --from;
            // The least that clears this gap. Past it is always enough.
            unsigned gap = *std::find_if(placed[i].movx.begin(), placed[i].movx.end(), inGap) / kMovxGapEvery;
            auto clears = [&](unsigned n) {
                for (size_t k = from; k < placed.size() && placed[k].at / kMovxGapEvery <= gap; ++k)
                    for (unsigned m : placed[k].movx)
                        if ((m + n) / kMovxGapEvery == gap && inGap(m + n)) return false;
                return true;
            };
            unsigned n = 1;
            while (!clears(n)) ++n;
            filler[placed[from].name] += n;
            for (size_t k = from; k < placed.size(); ++k) {
                placed[k].at += n;
                for (unsigned &m : placed[k].movx) m += n;
            }
            changed = true;
        }
        if (!changed) {
            if (last != 0) errs() << "mcc51: 2 KiB page errors outside the call and jump sites\n";
            if (last == 0 && opts.verbose)
                for (auto &[name, n] : filler) errs() << "mcc51: " << n << " bytes before " << name << " for movx\n";
            return last == 0;
        }
        if (!emitUnits() || C.errors) return false;
        last = assembleAndLink(true);
        if (last < 0) return false;
    }
    C.error("mcc51", "cannot keep movx out of the addresses where it may fail; -mno-movx-gap leaves it there");
    return false;
}

std::string Backend::demotionCandidate(const std::set<std::string> &done) const {
    std::string best;
    unsigned most = 0;
    for (const auto &chain : overflow_)
        for (auto [g, n] : chain) {
            std::string name = cloneOrigin(funcs[g].F->getName().str());
            if (n > most && !done.count(name) && !funcs[g].F->hasFnAttribute(Attribute::Naked)) {
                best = name;
                most = n;
            }
        }
    return best;
}

// Whether every entry to F is a direct call in C, so that its calling
// convention can change. Not for a function named by assembly, nor a copy
// made for an interrupt, whose calls may later enter the original.
static bool onlyCalledDirectly(const llvm::Function &F) {
    return !F.isDeclaration() && F.hasLocalLinkage() && !F.hasFnAttribute(Attribute::Naked) &&
           !F.hasFnAttribute(kAttrAsmRef) && !F.hasFnAttribute(kAttrInterrupt) && !F.hasFnAttribute(kAttrCloneOf) &&
           all_of(F.uses(), [&](const Use &U) {
               auto *call = dyn_cast<CallInst>(U.getUser());
               return call && call->isCallee(&U) && call->getCalledFunction() == &F;
           });
}

bool Backend::layout() {
    if (!prepareForCodeGen(M, opts.demote, opts.demoteAll)) return false;
    if (!placeGlobals()) return false;
    // A one-byte argument often comes straight from a load or arithmetic
    // in A. Keep the public convention for any possible indirect or asm
    // entry, and for both sides of a possible interrupt clone merger.
    std::set<const llvm::Function *> cloned; // functions with a copy for an interrupt
    for (auto &F : M)
        if (F.hasFnAttribute(kAttrCloneOf)) cloned.insert(M.getFunction(F.getFnAttribute(kAttrCloneOf).getValueAsString()));
    if (opts.peephole)
        for (auto &F : M)
            if (onlyCalledDirectly(F) && !cloned.count(&F) && F.arg_size() == 1 && C.byteSize(F.getArg(0)->getType()) == 1)
                C.accArg.insert(&F);
    if (!selectAll()) return false;
    // Fixed locals follow the allocas in their function's XRAM frame.
    for (GlobalVariable &GV : M.globals())
        if (auto it = C.globals.find(&GV); it != C.globals.end() && it->second.frame)
            it->second.addr += funcs[index.at(frameOwner(GV))].MF.xframeSize;
    for (auto [F, size] : frameObjects_) funcs[index.at(F)].MF.xframeSize += size;
    // Callees first: a direct call of a function already allocated changes
    // only the registers that function writes, so values in the others
    // stay in registers across it. Other calls change all of them.
    std::map<int, int> bySym;
    for (size_t i = 0; i < funcs.size(); ++i) bySym[C.intern(funcs[i].MF.name)] = int(i);
    std::vector<int> order;
    std::vector<char> state(funcs.size(), 0);
    std::function<void(int)> visit = [&](int f) {
        if (state[f]) return;
        state[f] = 1;
        for (auto &B : funcs[f].MF.blocks)
            for (auto &I : B.insts)
                if (I.op == Op::LCALL && I.a.kind == Operand::Func)
                    if (auto it = bySym.find(I.a.sym); it != bySym.end()) visit(it->second);
        order.push_back(f);
    };
    for (size_t i = 0; i < funcs.size(); ++i) visit(int(i));
    auto allocate = [&](mir::Function &MF, bool abiFirst) {
        allocateRegisters(MF, opts.mergeCopies, abiFirst);
        if (std::string bad = verifyAllocation(MF); !bad.empty()) {
            C.error("mcc51", "internal error: register allocation of '" + MF.llvmName + "' " + bad);
            return false;
        }
        lowerParallelCopies(MF);
        if (opts.peephole) {
            removeRedundantAccMoves(MF);
            foldDeadCopies(MF);
            if (useIncDec(MF)) foldDeadCopies(MF);
            useDjnz(MF);
            useBitJumps(MF);
            compareInPlace(MF);
            compareWithCjne(MF);
            incDec16(MF);
            combineDptrLoads(MF);
            trackDptr(MF);
            removeRedundantAccMoves(MF);
            shortenImmediates(MF);
        }
        MF.clobbers = writtenRegisters(MF);
        return true;
    };
    auto cost = [&](const mir::Function &MF) {
        int bytes = 0;
        for (const auto &B : MF.blocks)
            for (const Inst &I : B.insts) bytes += instSize(C, MF, I);
        // Break ties in favour of leaving more registers for callers.
        return std::pair(bytes, std::popcount(MF.clobbers));
    };
    std::vector<mir::PhysMask> inputs(funcs.size(), mir::kAllPhys);
    std::vector<char> done(funcs.size(), 0);
    // Registers that equal A when a function returns: a caller that needs
    // the result in A has it there.
    std::vector<mir::PhysMask> same(funcs.size(), 0);
    for (int f : order) {
        FuncInfo &fi = funcs[f];
        for (auto &B : fi.MF.blocks)
            for (auto &I : B.insts)
                if (I.op == Op::LCALL && I.a.kind == Operand::Func)
                    if (auto it = bySym.find(I.a.sym); it != bySym.end() && done[it->second]) {
                        I.defs = funcs[it->second].MF.clobbers;
                        I.uses &= inputs[it->second];
                        I.same = same[it->second];
                    }
        // Try the usual loop-weighted order and one that gives argument
        // and result registers first choice. Compare after copy lowering
        // and peepholes, when the price of each assignment is visible.
        auto &MF = fi.MF;
        if (opts.peephole && MF.numVRegs) {
            mir::Function alt = MF;
            if (!allocate(MF, false) || !allocate(alt, true)) return false;
            if (alt.numSlots <= MF.numSlots && cost(alt) < cost(MF)) MF = std::move(alt);
        } else if (!allocate(MF, false)) return false;
        // Callers can drop argument moves for bytes the final code
        // never reads. A clone's calls may later enter the original,
        // whose register allocation can be different.
        if (opts.peephole && !fi.F->hasFnAttribute(kAttrCloneOf)) inputs[f] = inputRegisters(MF);
        if (opts.peephole && !fi.F->hasFnAttribute(kAttrCloneOf) && !cloned.count(fi.F)) same[f] = registersEqualToAcc(MF);
        done[f] = 1;
    }
    if (opts.peephole) dropUnreadResults(order, bySym, cloned);
    mergeFramelessClones();
    if (!buildCallGraph()) return false;
    computeRegUse();
    insertFrameCode();
    return layoutFrames() && !C.errors;
}

// Callers first: note that a function whose callers go on with A returns
// it, and let one that is only called directly skip the result registers
// that no caller reads.
void Backend::dropUnreadResults(const std::vector<int> &calleesFirst, const std::map<int, int> &bySym,
                                const std::set<const llvm::Function *> &cloned) {
    std::vector<mir::PhysMask> read(funcs.size(), 0);
    for (size_t k = calleesFirst.size(); k-- > 0;) {
        const int f = calleesFirst[k];
        mir::Function &MF = funcs[f].MF;
        const bool free = onlyCalledDirectly(*funcs[f].F) && !cloned.count(funcs[f].F);
        bool dropped = false;
        for (auto &B : MF.blocks)
            for (Inst &I : B.insts) {
                if (I.op != Op::RET) continue;
                const mir::PhysMask uses = free ? I.uses & read[f] : I.uses;
                dropped |= uses != I.uses;
                I.uses = uses | (read[f] & bit(mir::A));
            }
        if (dropped) foldDeadCopies(MF);
        for (auto [call, regs] : resultsRead(MF)) {
            call->same &= regs; // the callee may leave the others alone
            if (call->a.kind == Operand::Func)
                if (auto it = bySym.find(call->a.sym); it != bySym.end()) read[it->second] |= regs;
        }
    }
}

// Functions whose timing matters: handlers, functions called from a tight
// loop (see hotLoopDepth) and everything they call. A call through a
// pointer in a tight loop makes every callee of its function hot.
std::vector<bool> Backend::hotFunctions() {
    std::map<int, int> bySym;
    for (size_t i = 0; i < funcs.size(); ++i) bySym[C.intern(funcs[i].MF.name)] = int(i);
    std::vector<bool> hot(funcs.size(), false);
    std::vector<int> work;
    for (size_t i = 0; i < funcs.size(); ++i) {
        mir::Function &MF = funcs[i].MF;
        if (MF.interrupt) work.push_back(int(i));
        computeCFG(MF);
        for (const mir::Block &B : MF.blocks) {
            if (B.loopDepth < hotLoopDepth(MF)) continue;
            for (const mir::Inst &I : B.insts) {
                if ((I.op != Op::LCALL && I.op != Op::LJMP) || I.a.kind != Operand::Func) continue;
                if (auto it = bySym.find(I.a.sym); it != bySym.end()) work.push_back(it->second);
                else work.insert(work.end(), funcs[i].callees.begin(), funcs[i].callees.end());
            }
        }
    }
    while (!work.empty()) {
        int f = work.back();
        work.pop_back();
        if (hot[f]) continue;
        hot[f] = true;
        work.insert(work.end(), funcs[f].callees.begin(), funcs[f].callees.end());
    }
    return hot;
}

// Estimate how often each machine block runs, from the IR its instructions
// came from. A block without any takes the highest estimate around it.
// The loops that selection makes, for copies and shifts, are not in the IR.
// They are there to be fast, so they count as running all the time.
void Backend::estimateRuns() {
    const RunFrequencies runs = estimateFrequencies(M, *opts.sources, opts.profile);
    passBlock = runs.passBlock;
    for (FuncInfo &fi : funcs) {
        computeCFG(fi.MF);
        std::vector<mir::Block *> unknown;
        for (mir::Block &B : fi.MF.blocks) {
            B.runs = -1;
            for (const Inst &I : B.insts) {
                if (!I.src) continue;
                const BasicBlock *BB = I.src->getParent();
                B.runs = std::max(B.runs, runs.of(*BB) / runs.pass);
                auto depth = runs.loops.find(BB);
                if (depth != runs.loops.end() && B.loopDepth > depth->second)
                    B.runs = std::numeric_limits<double>::infinity();
            }
            if (B.runs < 0) unknown.push_back(&B);
        }
        for (mir::Block *B : unknown)
            for (const auto *near : {&B->preds, &B->succs})
                for (int n : *near) B->runs = std::max(B->runs, fi.MF.blocks[size_t(n)].runs);
        for (mir::Block *B : unknown)
            if (B->runs < 0) B->runs = runs.of(fi.F->getEntryBlock()) / runs.pass;
    }
}

// Whether a fragment may hold I. Accesses to device registers stay where
// they are: some, such as flash unlock sequences, count on what surrounds
// them. A, B and DPTR are ordinary registers here.
bool Backend::movable(const Inst &I) const {
    if (I.src && opts.sources->within(*I.src, &SourceFunction::noOutline)) return false;
    switch (I.op) {
    case Op::LABEL: case Op::ASM: case Op::TEXT: case Op::PCOPY: case Op::JTAB: case Op::JZ: case Op::JNZ:
    case Op::JC: case Op::JNC: case Op::JB: case Op::JNB: case Op::CJNE: case Op::DJNZ: case Op::SJMP:
    case Op::LJMP: case Op::JMP: case Op::RET: case Op::RETI: case Op::PUSH: case Op::POP: case Op::NOP:
        return false;
    case Op::LCALL:
        // Naked code may look at the stack.
        if (I.a.kind != Operand::Func) return false;
        for (const FuncInfo &fi : funcs)
            if (fi.MF.naked && fi.MF.name == C.sym(I.a.sym)) return false;
        return true;
    default:
        break;
    }
    auto plain = [](unsigned addr) {
        return addr < 0x80 || addr == 0xe0 || addr == 0xf0 || addr == 0x82 || addr == 0x83;
    };
    for (const Operand *o : {&I.a, &I.b, &I.c}) {
        if (o->kind == Operand::Dir && !plain(unsigned(o->value))) return false;
        if (o->kind == Operand::Bit && o->value >= 0x80 && !plain(unsigned(o->value) & 0xf8)) return false;
        if (o->kind != Operand::Sym && o->kind != Operand::BitSym) continue;
        if (StringRef(C.sym(o->sym)).starts_with("__oa")) continue; // stack-passed arguments
        const GlobalPlace *p = nullptr;
        for (const auto &[GV, q] : C.globals)
            if (q.sym == o->sym) p = &q;
        if (!p || p->kind == GlobalPlace::Sfr) return false;
        if (p->kind == GlobalPlace::Bit && p->absolute && p->addr >= 0x80) return false;
    }
    return true;
}

// Share repeated code, except in handlers and what they call, whose timing
// is left alone, and in critical functions, which hold interrupts off.
void Backend::outline(const std::vector<bool> &handler) {
    std::vector<mir::Function> before;
    for (const FuncInfo &fi : funcs) before.push_back(fi.MF);
    std::vector<bool> barred(funcs.size());
    for (size_t i = 0; i < funcs.size(); ++i)
        barred[i] = handler[i] || funcs[i].MF.naked || funcs[i].MF.critical;
    for (;;) {
        std::vector<mir::Function *> from;
        for (size_t i = 0; i < funcs.size(); ++i) from.push_back(barred[i] ? nullptr : &funcs[i].MF);
        fragments = outlineFragments(C, from, [&](const Inst &I) { return movable(I); }, opts.outlineAll);
        unsigned need = worstStack();
        if (stackStart + need <= kIramEnd) {
            stackNeed = need;
            break;
        }
        // Too deep: leave out the functions on the deepest calls and start again.
        for (size_t i = 0; i < funcs.size(); ++i) funcs[i].MF = before[i];
        fragments.clear();
        bool any = false;
        for (int f = mainIdx; f >= 0;) {
            any |= !barred[f];
            barred[f] = true;
            int next = -1;
            for (int c : funcs[f].callees)
                if (next < 0 || funcs[c].depth > funcs[next].depth) next = c;
            f = next;
        }
        if (!any) {
            stackNeed = worstStack();
            return;
        }
    }
    if (opts.verbose)
        for (const Fragment &f : fragments)
            errs() << "mcc51: " << f.MF.name << " shared by " << f.sites << " places, saves " << f.saved << " bytes\n";
}

bool Backend::run() {
    if (!layout() || !checkAbsoluteXdata()) return false;
    estimateRuns();
    if (opts.peephole) {
        std::vector<bool> hot = hotFunctions();
        // Code that runs for a handler keeps its timing; elsewhere, threading
        // only removes jumps.
        std::vector<bool> handler(funcs.size(), false);
        std::vector<int> work;
        for (size_t i = 0; i < funcs.size(); ++i)
            if (funcs[i].MF.interrupt) work.push_back(int(i));
        while (!work.empty()) {
            int f = work.back();
            work.pop_back();
            if (handler[f]) continue;
            handler[f] = true;
            work.insert(work.end(), funcs[f].callees.begin(), funcs[f].callees.end());
        }
        for (size_t i = 0; i < funcs.size(); ++i) {
            FuncInfo &fi = funcs[i];
            convertTailCalls(fi.MF);
            inlineReturns(fi.MF);
            if (!hot[i] && opts.profileMap.empty()) mergeTails(fi.MF, [&](const mir::Inst &I) { return instSize(C, fi.MF, I); });
            if (!handler[i] && opts.profileMap.empty()) threadJumps(fi.MF, [&](const mir::Inst &I) { return instSize(C, fi.MF, I); });
            addCarryFirst(fi.MF);
            copyThroughAcc(fi.MF);
            removeRedundantAccMoves(fi.MF, AccMode::Reuse);
            if (!handler[i]) invertBranches(fi.MF);
            fi.MF.relaxBranches = true;
        }
        if (opts.outline && opts.profileMap.empty()) outline(handler);
    }
    if (!emitUnits() || C.errors) return false;
    if (!emitProgramModule()) return false;
    if (opts.verbose)
        errs() << "mcc51: frames " << hex(frameBase, 2) << "-" << hex(frameEnd, 2) << ", stack from "
               << hex(stackStart, 2) << " needs " << stackNeed << ", xovl " << xovlSize << "\n";
    if (assembleAndLink() != 0) return false;
    if (opts.pagedJumps && !relaxPagedSites()) return false;
    if (C.cpu->movxGap && !keepMovxGaps()) return false;
    if (!checkXram()) return false;
    return opts.profileMap.empty() || writeProfileMap();
}

} // namespace

// Expected byte accesses. With a profile, normalize to one event-loop pass.
static std::map<std::string, double> accessFrequencies(Module &M, const BackendOptions &opts) {
    const RunFrequencies runs = estimateFrequencies(M, *opts.sources, opts.profile);
    const double passes = opts.profile ? runs.pass * runs.profileWeight() : 1;
    std::map<std::string, double> result;
    for (GlobalVariable &GV : M.globals()) {
        double total = 0;
        std::vector<const User *> users(GV.user_begin(), GV.user_end());
        while (!users.empty()) {
            const User *U = users.back();
            users.pop_back();
            if (auto *I = dyn_cast<Instruction>(U)) {
                // Each byte takes an access of its own.
                Type *T = isa<StoreInst>(I) ? cast<StoreInst>(I)->getValueOperand()->getType() : I->getType();
                double bytes = isa<LoadInst, StoreInst>(I) ? double(M.getDataLayout().getTypeStoreSize(T)) : 1;
                total += runs.of(*I->getParent()) * bytes;
            } else if (isa<ConstantExpr>(U)) users.insert(users.end(), U->user_begin(), U->user_end());
        }
        result[GV.getName().str()] = total / passes;
    }
    return result;
}

// Bytes of direct RAM for the objects accessed most often as the program
// runs. A few carry most of the time, such as a tick count read in every
// wait loop, while accesses that appear often in the code save the most
// flash. Reserve this much even without a profile.
constexpr unsigned kFrequentBytes = 8;

// Choose the XDATA objects to place in direct RAM. A trial layout without
// promotion gives the room the static frames leave below 0x80. The objects
// that run most often go first, for a few bytes, then those with the
// highest benefit per byte. Direct accesses need fewer
// temporaries, so frames usually shrink: while a trial layout with the
// choice leaves room, more objects are added. A failing trial drops the
// last object added.
static void choosePromotions(Module &M, BackendOptions &opts, const Backend &probe, Module &probeModule) {
    BackendOptions trial = opts;
    trial.quiet = true;
    auto cands = probe.promotable();
    std::stable_sort(cands.begin(), cands.end(), [](const auto &a, const auto &b) {
        if (a.accesses * b.size != b.accesses * a.size) return a.accesses * b.size > b.accesses * a.size;
        return a.name < b.name;
    });
    std::map<std::string, double> frequency = accessFrequencies(probeModule, opts);
    auto byFrequency = cands;
    std::stable_sort(byFrequency.begin(), byFrequency.end(), [&](const auto &a, const auto &b) {
        return frequency[a.name] * b.size > frequency[b.name] * a.size;
    });
    std::set<std::string> frequent;
    unsigned left = kFrequentBytes;
    for (const auto &c : byFrequency)
        if (c.size <= left) {
            frequent.insert(c.name);
            left -= c.size;
        }
    auto rest = std::stable_partition(cands.begin(), cands.end(), [&](const auto &c) { return frequent.count(c.name) != 0; });
    if (opts.profile) {
        // A wide, busy object may just miss the first few bytes. For
        // the remaining space, one byte access per pass is worth four
        // static accesses. Without a profile loop estimates are too
        // noisy to spend flash beyond the initial reservation.
        auto benefit = [&](const auto &c) { return c.accesses + 4 * frequency.at(c.name); };
        std::stable_sort(rest, cands.end(), [&](const auto &a, const auto &b) {
            return benefit(a) * b.size > benefit(b) * a.size;
        });
    }
    std::vector<std::string> chosen;
    std::set<std::string> taken;
    auto add = [&](unsigned room) {
        bool grew = false;
        for (const auto &c : cands)
            if (!taken.count(c.name) && c.size <= room) {
                chosen.push_back(c.name);
                taken.insert(c.name);
                room -= c.size;
                grew = true;
            }
        return grew;
    };
    bool grew = add(probe.directFree()), shrinking = false;
    while (grew && !chosen.empty()) {
        trial.promote = std::set<std::string>(chosen.begin(), chosen.end());
        std::unique_ptr<Module> trialModule = CloneModule(M);
        Backend check(*trialModule, trial);
        if (check.layout()) {
            grew = !shrinking && add(check.directFree());
        } else {
            taken.erase(chosen.back());
            chosen.pop_back();
            shrinking = grew = true;
        }
    }
    opts.promote = std::set<std::string>(chosen.begin(), chosen.end());
}

// When the static frames do not fit in direct RAM, leave copies unmerged
// from then on: merging sometimes takes a frame byte more, and must not be
// why a program does not fit. If that is not enough, demote the function with the largest frame on the calls that
// fill it, and try again, until they fit or no function is left to demote. Its values that live across blocks go
// to the XRAM frame: slower, but the program builds. Then choose the XDATA
// objects for the direct RAM that is left. The first trial layout serves
// both, so a program whose frames fit is laid out as before.
static void chooseLayout(Module &M, BackendOptions &opts) {
    bool promote = opts.promoteData && opts.promote.empty();
    BackendOptions trial = opts;
    trial.quiet = true;
    for (;;) {
        std::unique_ptr<Module> probeModule = CloneModule(M);
        Backend probe(*probeModule, trial);
        if (probe.layout()) {
            opts.demote = trial.demote;
            opts.mergeCopies = trial.mergeCopies;
            if (promote) choosePromotions(M, opts, probe, *probeModule);
            return;
        }
        if (trial.mergeCopies) {
            trial.mergeCopies = false;
            continue;
        }
        std::string next = probe.demotionCandidate(trial.demote);
        if (next.empty()) {
            opts.demote = trial.demote; // the real run reports the closest layout
            opts.mergeCopies = trial.mergeCopies;
            return;
        }
        trial.demote.insert(next);
    }
}

bool generateProgram(Module &M, const BackendOptions &givenOpts, BackendResult *result) {
    BackendOptions opts = givenOpts;
    chooseLayout(M, opts);
    if (opts.verbose && givenOpts.mergeCopies && !opts.mergeCopies)
        errs() << "mcc51: copies stay unmerged for lack of direct RAM\n";
    if (opts.verbose && !opts.demote.empty()) {
        errs() << "mcc51: XRAM frames for the values of";
        for (const std::string &n : opts.demote) errs() << " " << n;
        errs() << "\n";
    }
    if (opts.verbose && !opts.promote.empty()) {
        errs() << "mcc51: direct RAM for";
        for (const std::string &n : opts.promote) errs() << " " << n;
        errs() << "\n";
    }
    Backend B(M, opts);
    if (!B.run()) return false;
    if (result) *result = B.result();
    return true;
}

} // namespace mcc51

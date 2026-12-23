// IR preparation for MCS-51 instruction selection: expand intrinsics the
// selector does not handle, clone code shared between interrupt handlers and
// the main line (static frames, docs/ABI.md).
#include "CodeGen/Prepare.h"
#include "CodeGen/Widths.h"
#include "Intrinsics.h"
#include "Program.h"
#include "Target.h"

#include <llvm/ADT/SetVector.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Transforms/Utils/Local.h>
#include <llvm/Transforms/Utils/ValueMapper.h>

using namespace llvm;

namespace mcc51 {

namespace {

bool isInterrupt(const Function &F) { return F.hasFnAttribute(kAttrInterrupt); }

// A constant the selector encodes directly: a number, or a symbol plus a
// constant offset, possibly converted between pointer spaces or to an integer.
bool isSymbolic(const Constant *K) {
    if (isa<ConstantInt>(K) || isa<GlobalValue>(K) || isa<ConstantPointerNull>(K) || isa<UndefValue>(K) ||
        isa<ConstantAggregateZero>(K))
        return true;
    auto *CE = dyn_cast<ConstantExpr>(K);
    if (!CE) return isa<ConstantAggregate>(K) || isa<ConstantDataSequential>(K);
    switch (CE->getOpcode()) {
    case Instruction::GetElementPtr:
        for (unsigned i = 1; i < CE->getNumOperands(); ++i)
            if (!isa<ConstantInt>(CE->getOperand(i))) return false;
        return isSymbolic(CE->getOperand(0));
    case Instruction::AddrSpaceCast:
    case Instruction::BitCast:
    case Instruction::PtrToInt:
        return isSymbolic(CE->getOperand(0));
    case Instruction::IntToPtr:
        return isa<ConstantInt>(CE->getOperand(0));
    default:
        return false;
    }
}

// Turn other constant expressions in instruction operands into instructions.
bool expandConstantExprs(Function &F) {
    bool changed = false;
    std::vector<Instruction *> work;
    for (Instruction &I : instructions(F)) work.push_back(&I);
    while (!work.empty()) {
        Instruction *I = work.back();
        work.pop_back();
        for (unsigned k = 0; k < I->getNumOperands(); ++k) {
            auto *CE = dyn_cast<ConstantExpr>(I->getOperand(k));
            if (!CE || isSymbolic(CE)) continue;
            Instruction *NI = CE->getAsInstruction();
            if (auto *Phi = dyn_cast<PHINode>(I)) NI->insertBefore(Phi->getIncomingBlock(k)->getTerminator()->getIterator());
            else NI->insertBefore(I->getIterator());
            NI->setDebugLoc(I->getDebugLoc());
            I->setOperand(k, NI);
            work.push_back(NI);
            changed = true;
        }
    }
    return changed;
}

// Whether a constant's users reach anything other than the llvm.used
// lists or dead constants.
bool reachesRealUse(const Constant *K) {
    for (const User *U : K->users()) {
        if (auto *GV = dyn_cast<GlobalVariable>(U)) {
            if (GV->getName() == "llvm.used" || GV->getName() == "llvm.compiler.used") continue;
            return true;
        }
        auto *C = dyn_cast<Constant>(U);
        if (!C || reachesRealUse(C)) return true;
    }
    return false;
}

} // namespace

// Address taken by C or inline assembly, other than by direct calls and the
// llvm.used lists.
bool isAddressTaken(const Function &F) {
    if (F.hasFnAttribute(kAttrAsmAddr)) return true;
    for (const Use &U : F.uses()) {
        const User *user = U.getUser();
        if (auto *CB = dyn_cast<CallBase>(user); CB && CB->isCallee(&U)) continue;
        if (auto *C = dyn_cast<Constant>(user); C && !isa<GlobalValue>(C) && !reachesRealUse(C)) continue;
        if (auto *GV = dyn_cast<GlobalVariable>(user);
            GV && (GV->getName() == "llvm.used" || GV->getName() == "llvm.compiler.used"))
            continue;
        return true;
    }
    return false;
}

namespace {

// Functions that may be called indirectly with this type: address taken.
std::vector<Function *> indirectTargets(Module &M, FunctionType *FT) {
    std::vector<Function *> out;
    for (Function &F : M)
        if (!F.isDeclaration() && isAddressTaken(F) && F.getFunctionType() == FT)
            out.push_back(&F);
    return out;
}

// Every function a constant initializer names.
void functionsIn(const Constant *C, SetVector<Function *> &out) {
    if (auto *F = dyn_cast<Function>(C)) {
        if (!F->isDeclaration()) out.insert(const_cast<Function *>(F));
        return;
    }
    for (const Use &U : C->operands())
        if (auto *K = dyn_cast<Constant>(U.get())) functionsIn(K, out);
}

// The functions an indirect callee can be when it is a whole entry loaded
// from a constant table, possibly cast through an integer of pointer size
// (as C51 programs write their dispatch tables), or a select or phi of
// such values. False if it is anything else.
bool tableTargets(const DataLayout &DL, Value *V, SetVector<Function *> &out, SmallPtrSet<Value *, 8> &seen) {
    if (!seen.insert(V).second) return true;
    V = V->stripPointerCasts();
    if (auto *F = dyn_cast<Function>(V)) {
        if (!F->isDeclaration()) out.insert(F);
        return true;
    }
    auto *Op = dyn_cast<Operator>(V);
    if (Op && (Op->getOpcode() == Instruction::IntToPtr || Op->getOpcode() == Instruction::PtrToInt) &&
        DL.getTypeSizeInBits(Op->getType()) == DL.getTypeSizeInBits(Op->getOperand(0)->getType()))
        return tableTargets(DL, Op->getOperand(0), out, seen);
    if (auto *LI = dyn_cast<LoadInst>(V)) {
        auto *GV = dyn_cast<GlobalVariable>(getUnderlyingObject(LI->getPointerOperand()));
        if (!GV || !GV->isConstant() || !GV->hasDefinitiveInitializer() ||
            DL.getTypeSizeInBits(LI->getType()) != DL.getPointerSizeInBits(AS_PROGRAM))
            return false;
        functionsIn(GV->getInitializer(), out);
        return true;
    }
    if (auto *S = dyn_cast<SelectInst>(V))
        return tableTargets(DL, S->getTrueValue(), out, seen) && tableTargets(DL, S->getFalseValue(), out, seen);
    if (auto *P = dyn_cast<PHINode>(V)) {
        for (Value *In : P->incoming_values())
            if (!tableTargets(DL, In, out, seen)) return false;
        return true;
    }
    return false;
}

} // namespace

// Direct and possible indirect callees of F.
SetVector<Function *> calleesOf(Module &M, Function &F) {
    SetVector<Function *> out;
    for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || CB->isInlineAsm()) continue;
        if (Function *G = CB->getCalledFunction()) {
            if (!G->isDeclaration()) out.insert(G);
            continue;
        }
        SetVector<Function *> fromTables;
        SmallPtrSet<Value *, 8> seen;
        if (tableTargets(M.getDataLayout(), CB->getCalledOperand(), fromTables, seen)) {
            out.insert(fromTables.begin(), fromTables.end());
        } else {
            for (Function *G : indirectTargets(M, CB->getFunctionType())) out.insert(G);
        }
    }
    return out;
}

namespace {

SetVector<Function *> reachable(Module &M, Function *root) {
    SetVector<Function *> seen;
    std::vector<Function *> work{root};
    while (!work.empty()) {
        Function *F = work.back();
        work.pop_back();
        if (!seen.insert(F)) continue;
        for (Function *G : calleesOf(M, *F)) work.push_back(G);
    }
    return seen;
}

// Bits and SFRs only have direct addresses. The optimizer can still merge
// accesses to several of them into one through a phi or select of their
// addresses. Number the candidates, mirror the phis and selects on those
// numbers and switch to one direct access per candidate.
class DirectAccesses {
public:
    bool run(Function &F) {
        std::vector<Instruction *> work;
        for (Instruction &I : instructions(F)) {
            Value *P = getLoadStorePointerOperand(&I);
            if (!P || isa<Constant>(P)) continue;
            unsigned as = P->getType()->getPointerAddressSpace();
            if ((as == AS_BIT || as == AS_SFR) && collect(P)) work.push_back(&I);
        }
        for (Instruction *I : work) split(I);
        // The old addresses, unless something else still uses them. Phis
        // can use each other in a cycle.
        SmallPtrSet<Instruction *, 16> dead(dead_.begin(), dead_.end());
        for (bool changed = true; changed;) {
            changed = false;
            for (Instruction *I : make_early_inc_range(dead))
                if (any_of(I->users(), [&](User *U) { return !dead.contains(dyn_cast<Instruction>(U)); })) {
                    dead.erase(I);
                    changed = true;
                }
        }
        for (Instruction *I : dead) I->replaceAllUsesWith(PoisonValue::get(I->getType()));
        for (Instruction *I : dead) I->eraseFromParent();
        return !work.empty();
    }

private:
    std::map<Constant *, unsigned> number_;
    std::vector<Constant *> leaves_;
    DenseMap<Value *, Value *> index_;
    std::vector<Instruction *> dead_;

    // Whether every address V can take is a constant. Numbers them.
    bool collect(Value *V) {
        SmallPtrSet<Value *, 16> seen;
        std::vector<Value *> stack{V};
        while (!stack.empty()) {
            Value *X = stack.back();
            stack.pop_back();
            if (!seen.insert(X).second) continue;
            if (auto *K = dyn_cast<Constant>(X)) {
                if (number_.emplace(K, leaves_.size()).second) leaves_.push_back(K);
            } else if (auto *S = dyn_cast<SelectInst>(X)) {
                stack.push_back(S->getTrueValue());
                stack.push_back(S->getFalseValue());
            } else if (auto *P = dyn_cast<PHINode>(X)) {
                for (Value *In : P->incoming_values()) stack.push_back(In);
            } else {
                return false;
            }
        }
        return leaves_.size() <= 256;
    }

    // The number of the address V holds, as an i16.
    Value *index(Value *V) {
        Type *T = Type::getInt16Ty(V->getContext());
        if (auto *K = dyn_cast<Constant>(V)) return ConstantInt::get(T, number_.at(K));
        if (Value *N = index_.lookup(V)) return N;
        if (auto *S = dyn_cast<SelectInst>(V)) {
            Value *t = index(S->getTrueValue()), *f = index(S->getFalseValue());
            auto *N = SelectInst::Create(S->getCondition(), t, f, "", S->getIterator());
            dead_.push_back(S);
            return index_[V] = N;
        }
        auto *P = cast<PHINode>(V);
        PHINode *N = PHINode::Create(T, P->getNumIncomingValues(), "", P->getIterator());
        index_[V] = N;
        for (unsigned k = 0; k < P->getNumIncomingValues(); ++k)
            N->addIncoming(index(P->getIncomingValue(k)), P->getIncomingBlock(k));
        dead_.push_back(P);
        return N;
    }

    void split(Instruction *I) {
        Value *P = getLoadStorePointerOperand(I);
        Value *idx = index(P);
        if (auto *PI = dyn_cast<Instruction>(P)) dead_.push_back(PI);
        // Candidates in a fixed order, each once.
        std::vector<Constant *> cands;
        SmallPtrSet<Value *, 16> seen;
        std::vector<Value *> stack{P};
        while (!stack.empty()) {
            Value *X = stack.back();
            stack.pop_back();
            if (!seen.insert(X).second) continue;
            if (auto *K = dyn_cast<Constant>(X)) cands.push_back(K);
            else if (auto *S = dyn_cast<SelectInst>(X)) stack.insert(stack.end(), {S->getFalseValue(), S->getTrueValue()});
            else for (Value *In : cast<PHINode>(X)->incoming_values()) stack.push_back(In);
        }
        std::sort(cands.begin(), cands.end(), [&](Constant *a, Constant *b) { return number_[a] < number_[b]; });
        BasicBlock *head = I->getParent();
        BasicBlock *tail = head->splitBasicBlock(I->getIterator());
        head->getTerminator()->eraseFromParent();
        LLVMContext &Ctx = I->getContext();
        PHINode *result = nullptr;
        if (isa<LoadInst>(I)) result = PHINode::Create(I->getType(), cands.size(), "", tail->begin());
        SwitchInst *S = nullptr;
        for (Constant *K : cands) {
            BasicBlock *BB = BasicBlock::Create(Ctx, "", head->getParent(), tail);
            Instruction *A = I->clone();
            A->setOperand(isa<LoadInst>(I) ? 0 : 1, K);
            A->insertInto(BB, BB->end());
            UncondBrInst::Create(tail, BB);
            if (result) result->addIncoming(A, BB);
            // Any other number cannot occur: the first candidate is the default.
            if (!S) S = SwitchInst::Create(idx, BB, cands.size(), head);
            else S->addCase(cast<ConstantInt>(ConstantInt::get(idx->getType(), number_[K])), BB);
        }
        if (result) I->replaceAllUsesWith(result);
        I->eraseFromParent();
    }
};

// Keep the integers and pointers that live across blocks in allocas, which
// get the XRAM frame instead of direct RAM: what LLVM's reg2mem does, and
// arguments too. For programs whose static frames do not fit.
void demoteValues(Function &F) {
    if (F.hasFnAttribute(Attribute::Naked)) return;
    // Bits and SFRs have no pointers to store.
    auto fits = [](Type *T) {
        return T->isIntegerTy() || (T->isPointerTy() && T->getPointerAddressSpace() != AS_BIT &&
                                    T->getPointerAddressSpace() != AS_SFR);
    };
    BasicBlock &entry = F.getEntryBlock();
    BasicBlock::iterator point = entry.begin();
    while (isa<AllocaInst>(point)) ++point;
    // Arguments are stored first and loaded where they are used.
    IRBuilder<> B(&entry, point);
    for (Argument &A : F.args()) {
        if (!fits(A.getType()) || A.use_empty()) continue;
        AllocaInst *slot = B.CreateAlloca(A.getType(), nullptr, A.getName() + ".slot");
        StoreInst *St = B.CreateStore(&A, slot);
        for (Use &U : make_early_inc_range(A.uses())) {
            if (U.getUser() == St) continue;
            auto *I = cast<Instruction>(U.getUser());
            Instruction *at = isa<PHINode>(I) ? cast<PHINode>(I)->getIncomingBlock(U)->getTerminator() : I;
            U.set(new LoadInst(A.getType(), slot, A.getName() + ".load", at->getIterator()));
        }
    }
    std::vector<Instruction *> live;
    std::vector<PHINode *> phis;
    for (Instruction &I : instructions(F)) {
        if (auto *P = dyn_cast<PHINode>(&I)) {
            if (fits(P->getType())) phis.push_back(P);
            continue;
        }
        if (!fits(I.getType()) || (isa<AllocaInst>(I) && I.getParent() == &entry)) continue;
        for (User *U : I.users())
            if (cast<Instruction>(U)->getParent() != I.getParent() || isa<PHINode>(U)) {
                live.push_back(&I);
                break;
            }
    }
    for (Instruction *I : live) DemoteRegToStack(*I, false, entry.begin());
    for (PHINode *P : phis) DemotePHIToStack(P, entry.begin());
}

} // namespace

std::string cloneOrigin(const std::string &name) {
    size_t dot = name.rfind(".isr");
    if (dot == std::string::npos || dot + 4 == name.size()) return name;
    for (size_t k = dot + 4; k < name.size(); ++k)
        if (!isdigit((unsigned char)name[k])) return name;
    return name.substr(0, dot);
}

// The optimizer writes &table[i].field as a scaled index from the table and
// then a constant step. When only that step uses the first address, give the
// constant to the table's address, where it costs nothing. The steps may
// pass outside the object on the way, so the new ones are not inbounds.
static void foldFieldOffsets(Function &F) {
    const DataLayout &DL = F.getDataLayout();
    std::vector<Instruction *> dead; // erased last: either one may come first in F
    for (Instruction &I : instructions(F)) {
        auto *field = dyn_cast<GetElementPtrInst>(&I);
        if (!field || !field->hasAllConstantIndices()) continue;
        auto *element = dyn_cast<GetElementPtrInst>(field->getPointerOperand());
        if (!element || !element->hasOneUse() || !isa<Constant>(element->getPointerOperand()) ||
            isa<ConstantPointerNull>(element->getPointerOperand()))
            continue;
        APInt off(DL.getIndexTypeSizeInBits(field->getType()), 0);
        if (!field->accumulateConstantOffset(DL, off)) continue;
        Type *I8 = Type::getInt8Ty(F.getContext());
        Constant *base = ConstantExpr::getGetElementPtr(I8, cast<Constant>(element->getPointerOperand()),
                                                        ConstantInt::get(F.getContext(), off));
        std::vector<Value *> idx(element->idx_begin(), element->idx_end());
        IRBuilder<> B(field);
        Value *N = B.CreateGEP(element->getSourceElementType(), base, idx);
        N->takeName(field);
        field->replaceAllUsesWith(N);
        dead.push_back(field);
        dead.push_back(element);
    }
    for (Instruction *I : dead) I->eraseFromParent();
}

Contexts contextsOf(Module &M) {
    Contexts ctx;
    auto addMainline = [&](Function *R) {
        for (Function *G : reachable(M, R)) ctx.mainline.insert(G);
    };
    if (Function *main = M.getFunction("main")) addMainline(main);
    for (Function &F : M) {
        if (F.isDeclaration()) continue;
        if (isInterrupt(F)) {
            ctx.handlers.push_back(&F);
            ctx.trees.push_back(reachable(M, &F));
        } else if (F.hasFnAttribute(kAttrAsmRef)) {
            addMainline(&F);
        }
    }
    return ctx;
}

bool prepareForCodeGen(Module &M, const std::set<std::string> &demote, bool demoteAll) {
    bool ok = true;
    for (Function &F : M)
        if (!F.isDeclaration()) {
            expandIntrinsics(F);
            DirectAccesses().run(F);
            if (demoteAll || demote.count(F.getName().str())) demoteValues(F);
            foldFieldOffsets(F);
            expandConstantExprs(F);
            ok &= widenIntegers(F);
        }
    if (!ok) return false;

    // Clone functions an interrupt handler shares with the main line or with
    // another handler, so each context has its own static frames.
    if (Contexts ctx = contextsOf(M); !ctx.handlers.empty()) {
        // Contexts must not share locals with a fixed address (FixedFramesPass).
        for (GlobalVariable &GV : M.globals())
            if (GV.hasAttribute(kAttrFrame))
                if (Function *F = M.getFunction(GV.getAttribute(kAttrFrame).getValueAsString()); F && ctx.count(F) > 1) {
                    errs() << "mcc51: internal error: '" << F->getName()
                           << "' has fixed locals but runs in several contexts\n";
                    ok = false;
                }
        const std::vector<Function *> &isrs = ctx.handlers;
        const auto &trees = ctx.trees;
        const SetVector<Function *> &mainline = ctx.mainline;
        std::map<Function *, unsigned> contexts;
        for (const auto &tree : trees)
            for (Function *G : tree) ++contexts[G];
        for (size_t k = 0; k < isrs.size(); ++k) {
            ValueToValueMapTy vmap;
            std::vector<std::pair<Function *, Function *>> clones;
            for (Function *G : trees[k]) {
                if (G == isrs[k] || (!mainline.contains(G) && contexts[G] == 1)) continue;
                if (isAddressTaken(*G)) {
                    errs() << where(*G) << ": error: '" << G->getName()
                           << "' is called indirectly and from interrupt handler '" << isrs[k]->getName()
                           << "'; it needs a reentrant frame, which is not supported yet\n";
                    ok = false;
                    continue;
                }
                Function *C = CloneFunction(G, vmap);
                C->setName(G->getName() + ".isr" + isrs[k]->getFnAttribute(kAttrInterrupt).getValueAsString());
                C->addFnAttr(kAttrCloneOf, G->getName());
                C->addFnAttr(kAttrCloneFor, isrs[k]->getName());
                clones.push_back({G, C});
                vmap[G] = C;
            }
            // Redirect calls inside the handler's tree to the clones.
            auto redirect = [&](Function &F) {
                for (Instruction &I : instructions(F))
                    if (auto *CB = dyn_cast<CallBase>(&I))
                        if (Function *G = CB->getCalledFunction())
                            if (auto it = vmap.find(G); it != vmap.end()) CB->setCalledOperand(it->second);
            };
            // Functions only this handler reaches were not cloned, but they can
            // call ones that were.
            for (Function *G : trees[k])
                if (!mainline.contains(G) && contexts[G] == 1) redirect(*G);
            for (auto &[G, C] : clones) redirect(*C);
        }
    }
    return ok;
}

} // namespace mcc51

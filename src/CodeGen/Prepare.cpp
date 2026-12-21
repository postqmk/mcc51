// IR preparation for MCS-51 instruction selection: expand intrinsics the
// selector does not handle, clone code shared between interrupt handlers and
// the main line (static frames, docs/ABI.md).
#include "CodeGen/Prepare.h"
#include "CodeGen/Widths.h"
#include "Intrinsics.h"
#include "Program.h"
#include "Target.h"

#include <llvm/ADT/SetVector.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>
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

} // namespace

// Direct and possible indirect callees of F.
SetVector<Function *> calleesOf(Module &M, Function &F) {
    SetVector<Function *> out;
    for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB || CB->isInlineAsm()) continue;
        if (Function *G = CB->getCalledFunction()) {
            if (!G->isDeclaration()) out.insert(G);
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

} // namespace

bool prepareForCodeGen(Module &M) {
    bool ok = true;
    for (Function &F : M)
        if (!F.isDeclaration()) {
            expandIntrinsics(F);
            expandConstantExprs(F);
            ok &= widenIntegers(F);
        }
    if (!ok) return false;

    // Clone functions an interrupt handler shares with the main line or with
    // another handler, so each context has its own static frames.
    std::vector<Function *> isrs;
    for (Function &F : M)
        if (!F.isDeclaration() && isInterrupt(F)) isrs.push_back(&F);
    if (!isrs.empty()) {
        std::map<Function *, unsigned> contexts;
        std::vector<SetVector<Function *>> trees;
        std::vector<Function *> roots;
        if (Function *main = M.getFunction("main")) roots.push_back(main);
        for (Function &F : M)
            if (!F.isDeclaration() && F.hasFnAttribute(kAttrAsmRef) && !isInterrupt(F)) roots.push_back(&F);
        SetVector<Function *> mainline;
        for (Function *R : roots)
            for (Function *G : reachable(M, R)) mainline.insert(G);
        for (Function *isr : isrs) {
            auto tree = reachable(M, isr);
            for (Function *G : tree) ++contexts[G];
            trees.push_back(tree);
        }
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

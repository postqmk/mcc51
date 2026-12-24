// Turns branches on combined conditions back into one branch per term.
//
// LLVM folds `if (a && b)` into a single branch on `select a, b, false`,
// because on most targets a flag costs less than a branch. The MCS-51 has no
// flags for compares: each term becomes a 0 or 1 in a register that is then
// tested, while a branch can test the compared byte itself. Splitting also
// lets the work only a later term needs move behind the earlier branch.
//
// Runs after the last simplifycfg, which would fold the branches again.
#include "Program.h"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/PatternMatch.h>

using namespace llvm;
using namespace llvm::PatternMatch;

namespace mcc51 {

// Move I, and what only it uses, from the end of one block to the start of
// the next, if nothing in between can tell. True if I moved.
static bool sink(Instruction *I, BasicBlock *from, BasicBlock *to) {
    if (I->getParent() != from || isa<PHINode>(I) || isa<AllocaInst>(I) || isa<CallBase>(I) || I->isTerminator() ||
        I->mayHaveSideEffects())
        return false;
    for (User *U : I->users())
        if (cast<Instruction>(U)->getParent() != to || isa<PHINode>(U)) return false;
    if (I->mayReadFromMemory()) {
        auto *L = dyn_cast<LoadInst>(I);
        if (!L || !L->isSimple()) return false;
        for (auto it = std::next(I->getIterator()); it != from->end(); ++it)
            if (it->mayWriteToMemory()) return false; // volatile and SFR reads count as writes
    }
    I->moveBefore(*to, to->getFirstInsertionPt());
    for (Value *op : I->operands())
        if (auto *O = dyn_cast<Instruction>(op)) sink(O, from, to);
    return true;
}

unsigned splitConditions(Function &F) {
    unsigned count = 0;
    std::vector<BasicBlock *> work;
    for (BasicBlock &BB : F) work.push_back(&BB);
    while (!work.empty()) {
        BasicBlock *BB = work.back();
        work.pop_back();
        auto *br = dyn_cast<CondBrInst>(BB->getTerminator());
        if (!br || br->getSuccessor(0) == br->getSuccessor(1)) continue;
        auto *cond = dyn_cast<Instruction>(br->getCondition());
        if (!cond || !cond->hasOneUse() || cond->getParent() != BB) continue;
        Value *first, *second;
        bool isAnd = match(cond, m_LogicalAnd(m_Value(first), m_Value(second)));
        if (!isAnd && !match(cond, m_LogicalOr(m_Value(first), m_Value(second)))) continue;

        BasicBlock *yes = br->getSuccessor(0), *no = br->getSuccessor(1);
        BasicBlock *decided = isAnd ? no : yes, *open = isAnd ? yes : no;
        BasicBlock *next = BasicBlock::Create(F.getContext(), BB->getName() + ".term", &F, BB->getNextNode());
        IRBuilder<> B(next);
        B.SetCurrentDebugLocation(br->getDebugLoc());
        // Hints about the whole condition hold for each term.
        B.CreateCondBr(second, yes, no)->copyMetadata(*br, LLVMContext::MD_prof);
        for (PHINode &P : decided->phis()) P.addIncoming(P.getIncomingValueForBlock(BB), next);
        for (PHINode &P : open->phis()) P.replaceIncomingBlockWith(BB, next);
        br->setCondition(first);
        br->setSuccessor(isAnd ? 0 : 1, next);
        cond->eraseFromParent();
        if (auto *I = dyn_cast<Instruction>(second)) sink(I, BB, next);
        ++count;
        work.push_back(BB);
        work.push_back(next);
    }
    return count;
}

} // namespace mcc51

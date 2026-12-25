#include "CodeGen/Frequency.h"
#include "CodeGen/Prepare.h"

#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/Analysis/BlockFrequencyInfo.h>
#include <llvm/Analysis/BranchProbabilityInfo.h>
#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/PostDominators.h>
#include <llvm/Analysis/ScalarEvolution.h>
#include <llvm/Analysis/TargetLibraryInfo.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Instructions.h>
#include <llvm/ADT/DepthFirstIterator.h>
#include <llvm/IR/ProfDataUtils.h>

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <vector>

using namespace llvm;

namespace mcc51 {

namespace {

// A guard, the block it seldom leads to, and how often it does: a search in
// a loop, or a branch that __builtin_expect calls unlikely.
struct Search {
    const BasicBlock *guard, *hit;
    double chance;
    bool hinted = false;
};

// LLVM gives a loop about 32 rounds and most branches even odds. Three
// things are known better from the shape of the code:
// - the rounds of a loop that counts to a constant;
// - a guard in a loop is a search: what some rounds skip is found at most
//   once in all of them, and half of the time not at all. With even odds,
//   work guarded in two nested loops would run hundreds of times;
// - branches one after the other that share a way out are the terms of one
//   condition, which goes either way as often. Per term, code behind a few
//   of them would look rare.
std::vector<Search> refineProbabilities(Function &F, DominatorTree &DT, LoopInfo &LI, BranchProbabilityInfo &BPI) {
    std::vector<Search> searches;
    TargetLibraryInfoImpl TLII(F.getParent()->getTargetTriple());
    TargetLibraryInfo TLI(TLII);
    AssumptionCache AC(F);
    ScalarEvolution SE(F, TLI, AC, DT, LI);
    PostDominatorTree PDT(F);
    constexpr unsigned kUnknownRounds = 32;

    // Take the way to Out from BB once in n times.
    auto set = [&](BasicBlock &BB, const BasicBlock *Out, unsigned n) {
        BranchProbability p(1, std::max(2u, n));
        SmallVector<BranchProbability, 2> probs{p, p.getCompl()};
        if (BB.getTerminator()->getSuccessor(1) == Out) std::swap(probs[0], probs[1]);
        BPI.setEdgeProbability(&BB, probs);
    };
    // Where a two-way branch goes if not to Out, or null.
    auto other = [](BasicBlock &BB, const BasicBlock *Out) -> BasicBlock * {
        auto *T = BB.getTerminator();
        if (T->getNumSuccessors() != 2 || T->getSuccessor(0) == T->getSuccessor(1)) return nullptr;
        return T->getSuccessor(0) == Out ? T->getSuccessor(1) : T->getSuccessor(1) == Out ? T->getSuccessor(0) : nullptr;
    };
    auto hinted = [](BasicBlock &BB) { return hasBranchWeightMD(*BB.getTerminator()); };
    auto nextTerm = [&](BasicBlock &BB, const BasicBlock *Out) -> BasicBlock * {
        BasicBlock *N = other(BB, Out);
        return N && !hinted(*N) && N->getSinglePredecessor() == &BB && other(*N, Out) && LI.getLoopFor(N) == LI.getLoopFor(&BB)
                   ? N : nullptr;
    };
    for (BasicBlock &BB : F)
        for (BasicBlock *Out : successors(&BB)) {
            if (!other(BB, Out) || hinted(BB)) continue;
            BasicBlock *P = BB.getSinglePredecessor();
            if (P && nextTerm(*P, Out) == &BB) continue; // not the first term
            std::vector<BasicBlock *> terms{&BB};
            while (BasicBlock *N = nextTerm(*terms.back(), Out)) terms.push_back(N);
            if (terms.size() < 2) continue;
            for (size_t i = 0; i < terms.size(); ++i) set(*terms[i], Out, unsigned(2 * terms.size() - i));
        }
    for (BasicBlock &BB : F) {
        Loop *L = LI.getLoopFor(&BB);
        auto *T = BB.getTerminator();
        uint64_t yes, no;
        if (extractBranchWeights(*T, yes, no) && yes + no) {
            bool first = yes < no;
            searches.push_back({&BB, T->getSuccessor(first ? 0 : 1), double(std::min(yes, no)) / double(yes + no), true});
            continue;
        }
        if (!L || T->getNumSuccessors() != 2 || !other(BB, T->getSuccessor(0))) continue;
        BasicBlock *S0 = T->getSuccessor(0), *S1 = T->getSuccessor(1);
        unsigned rounds = SE.getSmallConstantTripCount(L);
        if (L->contains(S0) != L->contains(S1)) {
            if (rounds && L->getExitingBlock() == &BB) set(BB, L->contains(S0) ? S1 : S0, rounds);
            continue;
        }
        // The event loop has no last round to find anything in.
        if (!L->contains(S0) || L->hasNoExitBlocks()) continue;
        bool skips0 = PDT.dominates(S0, &BB), skips1 = PDT.dominates(S1, &BB);
        if (skips0 == skips1) continue;
        unsigned n = 2 * (rounds ? rounds : kUnknownRounds);
        set(BB, skips0 ? S1 : S0, n);
        searches.push_back({&BB, skips0 ? S1 : S0, 1.0 / n});
    }
    return searches;
}

// A branch without anything known about it is a guess, and a dozen in a row
// make what follows look as if it hardly ever ran. For a loop its rounds
// multiply that error. So take no loop to be entered less than kLeast as often
// as the loop or function around it runs, unless a search or hint leads there.
std::map<const BasicBlock *, double> blockFrequencies(Function &F, DominatorTree &DT, LoopInfo &LI,
                                                      BlockFrequencyInfo &BFI, const std::vector<Search> &searches) {
    constexpr double kLeast = 1.0 / 8;
    auto raw = [&](const BasicBlock *BB) { return std::max(1.0, double(BFI.getBlockFreq(BB).getFrequency())); };
    std::map<const BasicBlock *, double> out;
    for (BasicBlock *BB : ReversePostOrderTraversal<Function *>(&F)) {
        const Loop *L = LI.getLoopFor(BB);
        const BasicBlock *top = L ? L->getHeader() : &F.getEntryBlock();
        if (BB != top) {
            out[BB] = out[top] * raw(BB) / raw(top);
            continue;
        }
        const BasicBlock *before = L ? L->getLoopPredecessor() : nullptr;
        if (!before) { // the entry, or a loop with several ways in
            out[BB] = raw(BB) / raw(&F.getEntryBlock());
            continue;
        }
        const Loop *around = L->getParentLoop();
        double least = kLeast * out[around ? around->getHeader() : &F.getEntryBlock()];
        for (const Search &s : searches)
            if ((around ? around->contains(s.guard) : s.hinted) && DT.dominates(BasicBlockEdge(s.guard, s.hit), BB)) least *= s.chance;
        out[BB] = std::max(out[before], least) * raw(BB) / raw(before);
    }
    return out;
}

} // namespace

// A profile can count some of its runs several times, to protect code that
// runs seldom but has to be fast. That is no reason to pay more here. What is
// in main's event loop, but in no loop inside it, runs at most once per pass,
// so a higher rate there is that weight.
double RunFrequencies::profileWeight() const {
    double weight = 1;
    if (!passBlock) return weight;
    Function &F = *const_cast<Function *>(passBlock->getParent());
    DominatorTree DT(F);
    LoopInfo LI(DT);
    for (const BasicBlock &BB : F)
        if (LI.getLoopFor(&BB) == LI.getLoopFor(passBlock)) weight = std::max(weight, of(BB) / pass);
    return weight;
}

RunFrequencies estimateFrequencies(Module &M, const Sources &sources, const Profile *profile) {
    RunFrequencies R;
    std::map<const Function *, std::vector<std::pair<const Function *, double>>> calls;
    std::set<const Function *> called;
    for (Function &F : M) {
        if (F.isDeclaration()) continue;
        DominatorTree DT(F);
        LoopInfo LI(DT);
        BranchProbabilityInfo BPI(F, LI);
        std::vector<Search> searches = refineProbabilities(F, DT, LI, BPI);
        BlockFrequencyInfo BFI(F, BPI, LI);
        std::map<const BasicBlock *, double> blocks = blockFrequencies(F, DT, LI, BFI, searches);
        for (BasicBlock &BB : F) {
            R.loops[&BB] = LI.getLoopDepth(&BB);
            double freq = R.block[&BB] = blocks[&BB];
            for (Instruction &I : BB) {
                auto *CB = dyn_cast<CallBase>(&I);
                if (!CB || CB->isInlineAsm()) continue;
                std::vector<Function *> targets;
                if (Function *G = CB->getCalledFunction()) targets.push_back(G);
                else targets = indirectTargets(M, CB->getFunctionType());
                for (const Function *G : targets) {
                    if (G->isDeclaration()) continue;
                    calls[&F].push_back({G, freq / double(targets.size())});
                    called.insert(G);
                }
            }
        }
        if (F.getName() == "main") {
            // The endless loop, or else the outermost loop that runs most.
            R.passBlock = &F.getEntryBlock();
            bool endless = false;
            for (const Loop *L : LI) {
                double header = R.block[L->getHeader()];
                if (header <= 0 || (endless && !L->hasNoExitBlocks())) continue;
                if (endless == L->hasNoExitBlocks() && R.passBlock != &F.getEntryBlock() && header <= R.pass) continue;
                endless = L->hasNoExitBlocks();
                R.pass = header;
                R.passBlock = L->getHeader();
            }
        }
    }
    // Callers before callees. Pointers that share a function type can close
    // a cycle that the program never runs; the call that does is left out.
    std::vector<const Function *> order;
    std::map<const Function *, int> state; // 1: being visited, 2: done
    std::function<void(const Function *)> visit = [&](const Function *F) {
        state[F] = 1;
        for (auto &[G, freq] : calls[F]) {
            if (state[G] == 1) freq = 0;
            else if (state[G] == 0) visit(G);
        }
        state[F] = 2;
        order.push_back(F);
    };
    for (Function &F : M)
        if (!F.isDeclaration() && !called.count(&F)) {
            R.entries[&F] = 1;
            visit(&F);
        }
    for (auto it = order.rbegin(); it != order.rend(); ++it)
        for (auto &[G, freq] : calls[*it]) R.entries[G] += R.entries[*it] * freq;
    if (profile) {
        const auto names = nameBlocks(M, sources);
        for (Function &F : M) {
            if (F.isDeclaration()) continue;
            DominatorTree DT(F);
            for (DomTreeNode *N : depth_first(&DT)) {
                const BasicBlock *BB = N->getBlock();
                auto name = names.find(BB);
                if (auto runs = name == names.end() ? std::nullopt : profile->runs(name->second)) {
                    R.known[BB] = *runs;
                } else if (BB == R.passBlock) {
                    // Once per pass, whatever leads to it: the counts leave out startup.
                    R.known[BB] = 1;
                } else if (const DomTreeNode *D = N->getIDom()) {
                    // The estimate, scaled as for the block all paths lead through.
                    auto above = R.known.find(D->getBlock());
                    double estimate = R.block[D->getBlock()];
                    if (above != R.known.end())
                        R.known[BB] = above->second * (estimate > 0 ? R.block[BB] / estimate : 1);
                }
            }
        }
    }
    for (Function &F : M)
        for (BasicBlock &BB : F) {
            // Judged by its last instruction with a position.
            for (Instruction &I : reverse(BB)) {
                if (!I.getDebugLoc()) continue;
                if (sources.within(I, &SourceFunction::hot)) R.known[&BB] = std::max(1.0, R.of(BB) / R.pass);
                else if (sources.within(I, &SourceFunction::cold)) R.known[&BB] = 0;
                break;
            }
        }
    return R;
}

} // namespace mcc51

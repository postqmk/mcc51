#include "CodeGen/Frequency.h"
#include "CodeGen/Prepare.h"

#include <llvm/Analysis/BlockFrequencyInfo.h>
#include <llvm/Analysis/BranchProbabilityInfo.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Instructions.h>

#include <algorithm>
#include <functional>
#include <set>
#include <vector>

using namespace llvm;

namespace mcc51 {

RunFrequencies estimateFrequencies(Module &M) {
    RunFrequencies R;
    std::map<const Function *, std::vector<std::pair<const Function *, double>>> calls;
    std::set<const Function *> called;
    for (Function &F : M) {
        if (F.isDeclaration()) continue;
        DominatorTree DT(F);
        LoopInfo LI(DT);
        BranchProbabilityInfo BPI(F, LI);
        BlockFrequencyInfo BFI(F, BPI, LI);
        double entry = std::max(1.0, double(BFI.getEntryFreq().getFrequency()));
        for (BasicBlock &BB : F) {
            double freq = R.block[&BB] = double(BFI.getBlockFreq(&BB).getFrequency()) / entry;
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
    return R;
}

} // namespace mcc51

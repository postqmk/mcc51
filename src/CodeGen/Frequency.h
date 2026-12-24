// How often the program runs its code, estimated from loops and branches.
#pragma once

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Module.h>

#include <map>

namespace mcc51 {

struct RunFrequencies {
    std::map<const llvm::BasicBlock *, double> block;  // runs per call of its function
    std::map<const llvm::BasicBlock *, unsigned> loops; // how many loops it is in
    std::map<const llvm::Function *, double> entries;  // calls per run of main or a handler
    // Runs of one pass of main's event loop, in the same unit: its loop
    // that never ends, or else its outermost loop that runs most. 1 when
    // main has no loop.
    double pass = 1;

    // Runs of BB while main or a handler runs once.
    double of(const llvm::BasicBlock &BB) const {
        auto b = block.find(&BB);
        auto e = entries.find(BB.getParent());
        return b == block.end() || e == entries.end() ? 0 : b->second * e->second;
    }
};

// LLVM's estimate for each function, carried from callers to callees.
RunFrequencies estimateFrequencies(llvm::Module &M);

} // namespace mcc51

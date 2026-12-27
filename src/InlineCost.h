// What a copy of a function costs on the 8051, for LLVM's inliner.
#pragma once

#include <llvm/IR/PassManager.h>

namespace mcc51 {

// LLVM's price of an instruction.
constexpr int kInstruction = 5;

// What LLVM's price of a copy of F leaves out, in the same units: LLVM
// counts an operation once, whatever its width.
int widthCost(const llvm::Function &F);

// Put the full price on each direct call, for the inliner that runs next.
struct PriceCallsPass : llvm::PassInfoMixin<PriceCallsPass> {
    llvm::PreservedAnalyses run(llvm::Function &F, llvm::FunctionAnalysisManager &);
};

// Take the prices off again: they are out of date once inlining is done.
struct ForgetPricesPass : llvm::PassInfoMixin<ForgetPricesPass> {
    llvm::PreservedAnalyses run(llvm::Module &M, llvm::ModuleAnalysisManager &);
};

} // namespace mcc51

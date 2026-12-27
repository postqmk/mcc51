// Calls through pointers whose targets the program determines.
#pragma once

#include <llvm/IR/PassManager.h>

namespace mcc51 {

// Follows the address of every object and function through the program:
// variables, arrays, parameters, results and constant tables. A call through
// a pointer that can only hold one function becomes a direct call.
//
// Constant tables that are only read at fixed offsets, such as structs of
// function pointers, are dropped if each read can only give one or two
// values. Which table a pointer refers to then decides between them, and the
// pointer holds a number instead of an address.
struct KnownPointersPass : llvm::PassInfoMixin<KnownPointersPass> {
    llvm::PreservedAnalyses run(llvm::Module &M, llvm::ModuleAnalysisManager &);
};

} // namespace mcc51

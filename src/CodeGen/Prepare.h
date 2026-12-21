// IR preparation before MCS-51 instruction selection.
#pragma once

#include <llvm/ADT/SetVector.h>

namespace llvm {
class Function;
class Module;
} // namespace llvm

namespace mcc51 {
// Returns false after printing diagnostics.
bool prepareForCodeGen(llvm::Module &M);
// Defined functions F may call directly, or indirectly through a pointer of
// a matching function type (any address-taken function of that type).
llvm::SetVector<llvm::Function *> calleesOf(llvm::Module &M, llvm::Function &F);
// Address taken by C or inline assembly, other than by direct calls and the
// llvm.used lists.
bool isAddressTaken(const llvm::Function &F);
} // namespace mcc51

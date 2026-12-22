// IR preparation before MCS-51 instruction selection.
#pragma once

#include <llvm/ADT/SetVector.h>

#include <set>
#include <string>

namespace llvm {
class Function;
class Module;
} // namespace llvm

namespace mcc51 {
// Functions named in demote, or all with demoteAll, keep the values that
// live across their blocks in the XRAM frame. Returns false after printing
// diagnostics.
bool prepareForCodeGen(llvm::Module &M, const std::set<std::string> &demote = {}, bool demoteAll = false);
// The function an interrupt clone was made from, by name.
std::string cloneOrigin(const std::string &name);
// Defined functions F may call directly, or indirectly through a pointer of
// a matching function type (any address-taken function of that type).
llvm::SetVector<llvm::Function *> calleesOf(llvm::Module &M, llvm::Function &F);
// Address taken by C or inline assembly, other than by direct calls and the
// llvm.used lists.
bool isAddressTaken(const llvm::Function &F);
} // namespace mcc51

// IR preparation before MCS-51 instruction selection.
#pragma once

#include <llvm/ADT/SetVector.h>

#include <set>
#include <string>
#include <vector>

namespace llvm {
class Function;
class FunctionType;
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
// The contexts that run at the same time: main with everything it reaches
// (and what else inline assembly may call), and each interrupt handler.
struct Contexts {
    llvm::SetVector<llvm::Function *> mainline;
    std::vector<llvm::Function *> handlers;
    std::vector<llvm::SetVector<llvm::Function *>> trees; // one per handler, which comes first
    // How many contexts reach F.
    unsigned count(llvm::Function *F) const {
        unsigned n = mainline.contains(F);
        for (const auto &t : trees) n += t.contains(F);
        return n;
    }
};
Contexts contextsOf(llvm::Module &M);
// Address taken by C or inline assembly, other than by direct calls and the
// llvm.used lists.
bool isAddressTaken(const llvm::Function &F);

// Functions that may be called indirectly with this type: address taken.
std::vector<llvm::Function *> indirectTargets(llvm::Module &M, llvm::FunctionType *FT);
} // namespace mcc51

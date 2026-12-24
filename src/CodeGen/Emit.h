// Assembly text for one allocated mcc51 machine function.
#pragma once

#include "CodeGen/Context.h"

#include <set>
#include <string>

namespace mcc51 {
// Body of MF in sdas8051 syntax, after allocation and copy lowering.
// Adds every symbol the body references to symsUsed.
// A call or long jump in the emitted body: its key for Context::shortSites
// and its line within the returned text, counted from 0.
struct EmitSite {
    int key, line;
};
// The line of the first instruction of each IR block that has any.
using BlockLines = std::map<const llvm::BasicBlock *, int>;
std::string emitFunctionBody(Context &C, const mir::Function &MF, std::set<int> &symsUsed,
                             std::vector<EmitSite> *sites = nullptr, BlockLines *blocks = nullptr);
// Bytes of one straight-line instruction of MF, before relaxation: calls
// and long jumps count in their long form.
int instSize(Context &C, const mir::Function &MF, const mir::Inst &I);
// The assembly of one straight-line instruction of MF, in its long form.
// Empty for a move to itself, which emits nothing.
std::string instText(Context &C, const mir::Function &MF, const mir::Inst &I);
} // namespace mcc51

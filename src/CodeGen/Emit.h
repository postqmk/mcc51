// Assembly text for one allocated mcc51 machine function.
#pragma once

#include "CodeGen/Context.h"

#include <set>
#include <string>

namespace mcc51 {
// Body of MF in sdas8051 syntax, after allocation and copy lowering.
// Adds every symbol the body references to symsUsed.
std::string emitFunctionBody(Context &C, const mir::Function &MF, std::set<int> &symsUsed);
} // namespace mcc51

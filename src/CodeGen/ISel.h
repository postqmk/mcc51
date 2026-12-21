// Instruction selection: LLVM IR function to mcc51 machine IR.
#pragma once

#include "CodeGen/Context.h"

namespace mcc51 {
bool selectFunction(Context &C, llvm::Function &F, mir::Function &MF);
} // namespace mcc51

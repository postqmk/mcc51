// Post-allocation clean-ups on mcc51 machine IR.
#pragma once

#include "CodeGen/MIR.h"

namespace mcc51 {
// Delete moves between A and a register or frame slot that already hold the
// same value, and loads into A of an immediate it already holds. Device
// registers and other memory are never assumed to keep their value.
// Returns the number of instructions removed.
unsigned removeRedundantAccMoves(mir::Function &MF);
} // namespace mcc51

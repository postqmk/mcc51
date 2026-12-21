// Register allocation and parallel-copy lowering for mcc51 machine IR.
#pragma once

#include "CodeGen/MIR.h"

#include <string>

namespace mcc51 {
// Operand roles of an instruction: which of a/b/c are read and written.
struct Roles {
    bool aUse = false, aDef = false, bUse = false, bDef = false, cUse = false;
};
Roles roles(const mir::Inst &I);

// Rebuild successor/predecessor lists and loop depths from the instructions.
void computeCFG(mir::Function &MF);
void allocateRegisters(mir::Function &MF);
// Check, with liveness computed afresh, that no instruction overwrites the
// register or frame byte of another live value. Run between allocation and
// parallel-copy lowering. Returns a description of the first conflict.
std::string verifyAllocation(const mir::Function &MF);
// Replace PCOPY with MOV sequences using the allocated locations.
void lowerParallelCopies(mir::Function &MF);
} // namespace mcc51

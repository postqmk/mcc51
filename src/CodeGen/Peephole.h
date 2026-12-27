// Post-allocation clean-ups on mcc51 machine IR.
#pragma once

#include "CodeGen/MIR.h"

#include <functional>

namespace mcc51 {
// Delete moves between A and a register or frame slot that already hold the
// same value, and loads into A of an immediate it already holds. Device
// registers and other memory are never assumed to keep their value.
// Returns the number of instructions removed or rewritten.
// Remove: drop moves that reload what A or a location already holds.
// Reuse: use equivalent sources for MOV and for doubling A.
enum class AccMode { Remove, Reuse };
unsigned removeRedundantAccMoves(mir::Function &MF, AccMode mode = AccMode::Remove);

// The registers R0-R7 that equal A at every return of MF (allocated).
mir::PhysMask registersEqualToAcc(const mir::Function &MF);

// For each call in MF, in order of blocks and instructions, the registers
// read after it returns and before they are written, A included.
std::vector<std::pair<mir::Inst *, mir::PhysMask>> resultsRead(mir::Function &MF);

// All registers except those R0-R7 dead on entry to the allocated
// function. Use before frame insertion and tail call conversion.
mir::PhysMask inputRegisters(mir::Function &MF);

// With liveness of R0-R7, frame slots, A and carry: delete moves into a register or
// slot that is dead afterwards, unless they read memory, and fold
// "mov R,src; mov dst,R" with R dead afterwards into "mov dst,src" when
// the 8051 has that form. Drop unused arithmetic and commute equality
// tests to use a value already in A when both A and carry die there.
// Run after allocation, before frame code.
unsigned foldDeadCopies(mir::Function &MF);

// "mov a,X; add a,#1; mov X,a" becomes "inc X" (and #0xff "dec X") when A
// and C are dead afterwards: written before they are read, following
// fall-through into the next block. Branch targets never expect a value in
// A or C. If only C is dead and X is a register or frame slot, A is loaded
// again: "inc X; mov a,X".
unsigned useIncDec(mir::Function &MF);

// "mov a,X; addc a,#0" becomes the byte shorter "clr a; addc a,X", with the
// same A and flags. Run after foldDeadCopies, which looks for the first form.
unsigned addCarryFirst(mir::Function &MF);

// "mov X,Y; mov a,Y" (or X) becomes "mov a,Y; mov X,a" when that is shorter,
// for X and Y in registers or frame slots. Run after foldDeadCopies.
unsigned copyThroughAcc(mir::Function &MF);

// Use inc/dec A when carry is dead, and share repeated constants in
// runs of copies when A is dead. Run after the other arithmetic folds.
void shortenImmediates(mir::Function &MF);

// "dec X; mov a,X; jnz L" with X a register or frame slot becomes
// "djnz X,L" when A is dead afterwards, and so does "jz" over a jump to L.
// Run after useIncDec.
unsigned useDjnz(mir::Function &MF);

// "anl a,#k; jz L" with one bit set in k becomes "jnb acc.n,L", and
// "mov c,bit; clr a; rlc a; jz L" becomes "jnb bit,L", when A and C are dead
// afterwards; jnz gives jb.
unsigned useBitJumps(mir::Function &MF);

// "mov a,X; cjne a,#k,L" with X a register or @Ri becomes "cjne X,#k,L"
// when A is dead afterwards on the fall-through path.
unsigned compareInPlace(mir::Function &MF);

// A byte compared with a constant and kept as 0/1 in A, with the byte in
// R0-R7 or @Ri, becomes cjne, which compares in place and sets C:
//   x == K: clr a; cjne x,#K,L; inc a; L:
//   x != K: clr a; cjne x,#K,L; dec a; L: inc a
//   x <  K: clr a; cjne x,#K,L; L: rlc a        (x >= K adds cpl c)
// Each is shorter and no slower than the arithmetic form it replaces.
unsigned compareWithCjne(mir::Function &MF);

// 16-bit +1 and -1 through A, in compiler-owned registers or frame slots,
// with A and C dead afterwards:
//   in place, R0-R7:   inc lo; cjne lo,#0,L; inc hi; L:        8 -> 5 bytes
//   in place, slot:    inc lo; mov a,lo; jnz L; inc hi; L:     12 -> 8 bytes
//   into DPTR:         mov dpl,lo; mov dph,hi; inc dptr        10 -> 5 bytes
// Decrements in place use dec and compare with 0xff. Globals and SFRs are
// left alone: the rewrite touches the high byte only on a carry, which
// would change their volatile accesses.
unsigned incDec16(mir::Function &MF);

// Adjacent "mov dpl,#lo" and "mov dph,#hi", in either order, become
// "mov dptr,#hi:lo": 3 bytes and 2 cycles less. Also for the two bytes of
// one symbol's address. Run after parallel copies are lowered; argument
// moves for naked callees make most of these pairs.
unsigned combineDptrLoads(mir::Function &MF);

// Within a block, a "mov dptr,#E" that reloads DPTR's known value is
// dropped, and one that loads the next address becomes "inc dptr". So is a
// "mov dpl,X; mov dph,Y" from registers or frame slots that DPTR was loaded
// from before, if neither they nor DPTR changed since.
unsigned trackDptr(mir::Function &MF);

// Turn a call whose return is the function's own (nothing but labels and
// jumps lead from it to a ret) into a jump. Handlers, critical and naked
// functions, whose returns restore state, are left alone. Run on final
// code, after frames and the call graph are laid out.
unsigned convertTailCalls(mir::Function &MF);

// Blocks that end in the same jump, tail call or return share their
// longest common tail: all but one jump to a single copy when that saves
// bytes. Only straight-line code merges, never inline assembly. Blocks in
// loops keep their code, except in main's outermost loop, the program's
// event loop; naked functions are left alone. size gives an instruction's
// bytes. Run on final code, and not on hot functions: see the caller.
unsigned mergeTails(mir::Function &MF, const std::function<int(const mir::Inst &)> &size);

// The loop depth from which blocks of MF are a tight loop: 1, or 2 in main,
// whose outermost loop is the program's event loop.
unsigned hotLoopDepth(const mir::Function &MF);

// Retarget each branch to where its target leads through empty blocks and
// unconditional jumps, unless a conditional branch would leave the reach
// of its short form (size gives an instruction's bytes), and drop jump-only
// blocks nothing reaches any more. Run on final code, and not on handlers
// or anything they call, whose timing is left alone.
unsigned threadJumps(mir::Function &MF, const std::function<int(const mir::Inst &)> &size);

// Turn a conditional branch over an unconditional jump into the opposite
// branch to the jump's target, including CJNE via XRL and JZ when A
// and carry are dead. Emission still expands out-of-range branches.
// Run last, and not on handlers or anything they call.
unsigned invertBranches(mir::Function &MF);

// Replace a jump to a block that only returns with the return itself.
// Same restrictions and timing as convertTailCalls.
unsigned inlineReturns(mir::Function &MF);
} // namespace mcc51

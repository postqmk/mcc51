// Expansion of LLVM integer intrinsics into plain operations.
#pragma once

namespace llvm {
class Function;
}

namespace mcc51 {
// Expand multiplications with an overflow check, up to 33 bits, and plain
// ones of 33 bits, which an unneeded check leaves behind. The result
// can hold 32-bit multiplications, so run this before those become helper
// calls. Returns true if the function changed.
bool expandMulOverflow(llvm::Function &F);
// Expand every other supported integer intrinsic. Run before selection,
// after the optimizer: it knows more about the intrinsics than about these
// expansions. Returns true if the function changed.
bool expandIntrinsics(llvm::Function &F);
} // namespace mcc51

// Integers the selector can handle: booleans and whole bytes.
#pragma once

namespace llvm {
class Function;
}

namespace mcc51 {
// Rewrite F so that every integer is i1 or a whole number of bytes, and i1
// only sees operations that make sense on the values 0 and 1. LLVM forms
// other widths, for example i9 for an overflow check between int8_t and
// uint8_t. Run after the last pass that can. Reports what it cannot rewrite
// and returns false.
bool widenIntegers(llvm::Function &F);
} // namespace mcc51

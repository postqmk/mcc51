// How inline assembly refers to a C symbol.
#pragma once

#include <llvm/ADT/StringRef.h>

namespace mcc51 {
struct AsmUse {
    bool call = false;    // lcall or acall to it
    bool jump = false;    // a jump or branch to it
    bool address = false; // anything else: its address may be stored or called
};
// symbol is the assembler name, with its leading underscore.
AsmUse asmUse(llvm::StringRef text, llvm::StringRef symbol);
} // namespace mcc51

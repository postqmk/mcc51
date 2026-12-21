// MCS-51 code generation for a linked, optimized program.
#pragma once

#include <llvm/IR/Module.h>

#include <string>

namespace mcc51 {

struct BackendOptions {
    std::string output;       // firmware.hex
    unsigned codeSize = 0xc000;
    unsigned xramSize = 0x1000;
    std::string sdas = "sdas8051";
    std::string sdld = "sdld";
    bool verbose = false;
};

// Generate assembly for every unit plus the program module, assemble and
// link. Returns false after diagnostics.
bool generateProgram(llvm::Module &M, const BackendOptions &opts);

} // namespace mcc51

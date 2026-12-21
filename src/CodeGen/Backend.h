// MCS-51 code generation for a linked, optimized program.
#pragma once

#include <llvm/IR/Module.h>

#include <string>
#include <vector>

namespace mcc51 {

struct BackendOptions {
    std::string output;       // firmware.hex
    unsigned codeSize = 0xc000;
    unsigned xramSize = 0x1000;
    std::string sdas = "sdas8051";
    std::string sdld = "sdld";
    bool verbose = false;
    bool peephole = true; // post-allocation clean-ups (Peephole.h)
};

// What was assembled and handed to sdld, program module first.
struct LinkedModule {
    std::string asmFile, relFile;
};

// The program's layout, for the build record.
struct BackendResult {
    std::vector<LinkedModule> linked;
    unsigned frameBase = 0, frameEnd = 0; // static frames in direct IRAM
    unsigned stackStart = 0, stackNeed = 0; // worst case over main and handlers
    unsigned xovlSize = 0;                  // XRAM frame overlay
};

// Generate assembly for every unit plus the program module, assemble and
// link. Returns false after diagnostics.
bool generateProgram(llvm::Module &M, const BackendOptions &opts, BackendResult *result);

} // namespace mcc51

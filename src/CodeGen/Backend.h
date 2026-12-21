// MCS-51 code generation for a linked, optimized program.
#pragma once

#include <llvm/IR/Module.h>

#include <set>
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
    bool pagedJumps = true; // acall/ajmp where the linked layout allows
    // Place XDATA objects whose address never escapes in free direct RAM.
    bool promoteData = true;
    std::set<std::string> promote; // the objects so placed; chosen when empty
    bool quiet = false;            // trial runs: count errors without printing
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
    struct DirectObject {
        std::string symbol, unit;
        unsigned address = 0, size = 0; // a bit address and 1 for bits
        bool bit = false;
    };
    std::vector<DirectObject> direct; // XDATA objects placed in direct RAM or bit memory
};

// Generate assembly for every unit plus the program module, assemble and
// link. Returns false after diagnostics.
bool generateProgram(llvm::Module &M, const BackendOptions &opts, BackendResult *result);

} // namespace mcc51

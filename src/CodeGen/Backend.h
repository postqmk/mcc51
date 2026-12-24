// MCS-51 code generation for a linked, optimized program.
#pragma once

#include <llvm/IR/Module.h>

#include "Profile.h"
#include "Sources.h"
#include "Target.h"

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
    // Share repeated instructions between functions where that is worth the
    // time (Outline.h). outlineAll does so whatever the time, for tests.
    bool outline = true, outlineAll = false;
    // Place XDATA objects whose address never escapes in free direct RAM.
    bool promoteData = true;
    std::set<std::string> promote; // the objects so placed; chosen when empty
    // Functions that keep values living across blocks in the XRAM frame,
    // chosen when the static frames do not fit in direct RAM. demoteAll
    // takes every function that way, for tests.
    std::set<std::string> demote;
    bool demoteAll = false;
    // Merge the ends of copies in register allocation. Turned off
    // when the static frames do not fit in direct RAM with it.
    bool mergeCopies = true;
    bool quiet = false;            // trial runs: count errors without printing
    const CpuProfile *cpu = &kCpuProfiles[0];
    const Sources *sources = nullptr; // for hot, cold and no_outline
    const Profile *profile = nullptr; // measured run frequencies, if any
    // Write where each named block is (Profile.h). Blocks are then neither
    // merged nor shared, so that a count belongs to one block.
    std::string profileMap;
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

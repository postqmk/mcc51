// Whole-program IR: load and normalize units, link, internalize, verify
// and optimize. The code generator consumes the resulting module.
#pragma once

#include "Sources.h"
#include "Target.h"

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>

#include <functional>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>

namespace mcc51 {

class Profile;

struct ProgramOptions {
    std::vector<std::string> inputs; // unit bitcode files
    std::string pipeline;            // empty: kDefaultPipeline
    std::string runtimeDir;          // runtime bitcode modules
    bool verbose = false;
    // Functions to keep out of line under their own symbol, for probes and
    // debugging. Matches the C name, including renamed statics (name.N).
    std::vector<std::string> keepFunctions;
    // Functions to inline at every direct call, matched the same way. A
    // build can name small functions on its hot path that it cannot mark
    // inline in their source.
    std::vector<std::string> inlineFunctions;
};

extern const char *const kDefaultPipeline;
extern const char *const kFinalPipeline; // see Program::finish
// Inliner threshold (LLVM's -inline-threshold). Code size dominates on
// this target, where a call costs little next to a duplicated body. A
// negative threshold inlines only what the last-call-to-static bonus
// covers, so a function is inlined only when that removes it. Sizes are
// flat from -50 to -1000 on the RK87 firmware.
constexpr int kDefaultInlineThreshold = -100;

// The same for functions declared inline (-inlinehint-threshold), where the
// higher of the two counts. LLVM's own 325 copies functions of dozens of
// instructions to every caller. With a profile only the tiny ones are left
// to this inliner, and inlineHotCalls copies others where it pays: on the
// RK87 firmware any value from 15 to 35 does the same. Without a profile
// nothing makes up for the calls, so keep the mid-sized ones inline too.
// LLVM adds half to the limit for a function without branches.
constexpr int kInlineKeywordThreshold = 200, kProfiledInlineKeywordThreshold = 25;

// Source position of an instruction or global, "file:line" or "<unknown>".
std::string where(const llvm::Instruction &I);
std::string where(const llvm::GlobalValue &GV);

// Longest common directory of the given paths ("." if none).
std::string commonDirectory(const std::vector<std::string> &paths);

// Unit path recorded on a global object ("" if none).
std::string unitOf(const llvm::GlobalObject &GO);

// Report each conversion from a qualified to a generic pointer whose
// address may have no place in the generic pointer map.
void checkPointerRanges(llvm::Module &M,
                        std::function<void(const std::string &loc, const std::string &msg)> report);

// Inline calls that the profile says run often enough to be worth a copy, and
// return the functions they were in.
std::vector<llvm::Function *> inlineHotCalls(llvm::Module &M, const Sources &sources, const Profile &profile, bool verbose);

// Give each term of a combined branch condition its own branch. Returns the
// number of branches added.
unsigned splitConditions(llvm::Function &F);

// A product of more than 16 bits by a constant that takes at most this many
// steps, shifts by one bit and additions, is expanded by the selector. A
// step takes 3 bytes of code for each byte of the product. More steps are
// longer than a call to the runtime with its arguments.
constexpr unsigned kSparseFactorSteps = 4;
bool isSparseFactor(const llvm::Value *V);

// One bitcode module linked into the program, for the build stamp.
struct UnitRecord {
    std::string bitcode;  // path given to link, or the runtime module
    std::string source;   // C file named by mcc51 -c
    std::string frontend; // "mcc51 <version>" that compiled it
    std::string producer; // llvm.ident: the Clang that generated the IR
    std::string sha256;   // of the bitcode file
    bool runtime = false;
};

class Program {
public:
    explicit Program(llvm::LLVMContext &ctx) : ctx_(ctx) {}
    // Load, normalize and link all units. Returns false after diagnostics.
    bool load(const ProgramOptions &opts);
    // Internalize everything except roots and delete unreachable code.
    void internalize(bool keepHelpers = false);
    // Lower SDCC hooks and recognised runtime calls before optimization.
    void prepare();
    bool optimize(const std::string &pipeline);
    // Copy and fill loops as llvm.memcpy and llvm.memset where the backend
    // expands those into counted loops.
    void recognizeCopyLoops();
    // Replace division and wide multiplication by runtime calls, link the
    // runtime modules they need and optimize again.
    bool lowerLibcalls(const std::string &pipeline);
    // The last IR passes: calls that a profile calls hot are inlined, then
    // locals get fixed addresses, with what follows from both. Does nothing with a custom pipeline.
    bool finish(const std::string &pipeline);
    // Check IR validity. With final, also check that the module uses only
    // constructs the backend supports and that every reference resolves.
    bool verify(bool final);
    // The CPU profile code is generated for; its registers become the
    // compiler's (see verify).
    void setCpu(const CpuProfile *cpu) { cpu_ = cpu; }
    // Inline hot calls by this profile (see finish).
    void setProfile(const Profile *profile) { profile_ = profile; }
    llvm::Module &module() { return *module_; }
    const std::vector<UnitRecord> &units() const { return units_; }
    const Sources &sources() const { return sources_; }
    unsigned errors() const { return errors_; }

private:
    std::unique_ptr<llvm::Module> parse(const std::string &path, UnitRecord *record = nullptr);
    bool normalizeUnit(llvm::Module &M, const std::string &unit, unsigned index);
    bool linkRuntime();
    bool lowerOps();
    bool runPasses(const std::string &pipeline);
    void error(const std::string &loc, const std::string &msg);

    llvm::LLVMContext &ctx_;
    std::unique_ptr<llvm::Module> module_;
    unsigned errors_ = 0;
    const CpuProfile *cpu_ = &kCpuProfiles[0];
    const Profile *profile_ = nullptr;
    bool verbose_ = false;
    std::set<std::string> reported_;
    std::string runtimeDir_, runtimeUnitDir_;
    std::set<std::string> linkedRuntime_;
    std::vector<std::string> keepFunctions_;
    unsigned nextUnit_ = 0;
    std::vector<UnitRecord> units_;
    Sources sources_;
    // Absolute objects by name: address space and address, for consistency.
    struct Abs {
        unsigned as;
        uint32_t addr;
        std::string loc;
    };
    std::map<std::string, Abs> absolute_;
};

} // namespace mcc51

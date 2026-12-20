// mcc51 frontend: preprocess with Clang, rewrite SDCC statement syntax,
// and compile the result to LLVM bitcode.
#pragma once

#include <string>
#include <vector>

namespace mcc51 {

struct CompileOptions {
    std::string input;
    std::string output;
    bool preprocessOnly = false;     // -E: write the adapted preprocessed text
    std::vector<std::string> cppArgs; // -D/-U/-I/-include/-iquote/-isystem
    std::vector<std::string> ccArgs;  // -W..., -std=..., extra -f flags
    std::string depFile;             // -MF
    std::vector<std::string> depTargets; // -MT
    bool depPhony = false;           // -MP
    bool verbose = false;
};

// Rewrite SDCC statement extensions in preprocessed C. Returns false and
// fills error on malformed input. Line structure is preserved exactly.
bool adaptPreprocessed(const std::string &in, std::string &out, std::string &error);

int compile(const CompileOptions &opts);

// Clang -cc1 arguments that define the mcc51 C dialect.
std::vector<std::string> dialectArgs();

} // namespace mcc51

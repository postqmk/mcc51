// How often a program ran its code in a simulator, for the outliner and the
// choice of objects for direct RAM. See docs/PROFILE.md.
//
// A block is named by the position of its first instruction, after the calls
// that inlining took it through:
//   main/12.5:keyboard_task/33.3:matrix_scan/5.9
// with the function the code is in now, then line and column of each call
// and what it called, then line and column in the last function. Lines count
// from the line that function starts on, so code elsewhere can change. A
// function that changed itself is known by its hash and then not used.
#pragma once

#include "Sources.h"

#include <llvm/IR/Module.h>

#include <map>
#include <optional>
#include <set>
#include <string>

namespace mcc51 {

// The names of the blocks of M that have one.
std::map<const llvm::BasicBlock *, std::string> nameBlocks(const llvm::Module &M, const Sources &sources);

class Profile {
public:
    bool read(const std::string &path); // false after a diagnostic
    bool write(const std::string &path) const;
    // Leave out what lies in functions that are different now, and return
    // their names.
    std::vector<std::string> dropChanged(const Sources &sources);
    // Runs per pass of main's event loop, if the block is in the profile.
    std::optional<double> runs(const std::string &block) const;

    // Add what one simulated run counted: a map from mcc51 link
    // --profile-map, and lines with an address and a count, both in the
    // image that link wrote. Of several runs the highest rate counts.
    bool add(const std::string &map, const std::string &counts);

private:
    std::map<std::string, std::set<std::string>> hashes_; // by function
    std::map<std::string, double> runs_;                   // by block
};

// mcc51 profile -o FILE MAP:COUNTS...
int profileMain(int argc, char **argv);

} // namespace mcc51

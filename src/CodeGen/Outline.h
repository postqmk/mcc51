// Shared fragments: runs of instructions that several functions repeat are
// emitted once and called.
#pragma once

#include "CodeGen/Context.h"

#include <functional>
#include <vector>

namespace mcc51 {

struct Fragment {
    mir::Function MF;
    int sym = -1;
    int before = -1;    // alternate entry falling into this function, or
    int after = -1;     // the function it is placed behind: the one with the most sites, or
    bool runInto = false; // one that runs into it instead of jumping
    unsigned sites = 0;
    int saved = 0;      // bytes, with every site a 3-byte call
};

// Move repeated instructions of the given functions into fragments, and
// call those instead. Null entries are left alone. movable tells which
// instructions may run from another place, with the return address of the
// fragment's call on the stack. A private loop label and its DJNZ may
// move together as part of a complete paged copy. A site whose function
// returns next jumps to the fragment, which returns for it.
//
// A call and return take time, so a site must save bytes in proportion to
// how often it runs (mir::Block::runs). Run on final code, after frames are
// laid out: instructions are equal if their assembly is. With anyTime, only
// bytes count.
std::vector<Fragment> outlineFragments(Context &C, const std::vector<mir::Function *> &funcs,
                                       const std::function<bool(const mir::Inst &)> &movable, bool anyTime = false);

} // namespace mcc51

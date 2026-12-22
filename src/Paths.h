// Where mcc51 finds its runtime, headers and external tools.
#pragma once

#include <string>

namespace mcc51 {

// The support directory: lib/mcc51 beside the executable's directory when
// installed or unpacked, or beside the executable in a build tree.
const std::string &supportDir();

std::string runtimeBitcodeDir(); // runtime/*.bc
std::string runtimeIncludeDir(); // mcc51's C headers
std::string builtinIncludeDir(); // Clang's freestanding headers

// An external tool: the environment variable if set, a copy in the
// support directory's bin/, the path configured at build time if it
// exists, then the first match on PATH. Empty if none is found.
std::string toolPath(const char *name, const char *envVar, const char *configured);

} // namespace mcc51

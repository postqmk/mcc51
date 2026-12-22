#include "Paths.h"

#include "Config.h"

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"

#include <cstdlib>

namespace mcc51 {

static int anchor;

const std::string &supportDir() {
    static const std::string dir = [] {
        std::string exe = llvm::sys::fs::getMainExecutable(nullptr, &anchor);
        llvm::SmallString<256> bin(llvm::sys::path::parent_path(exe));
        for (const char *up : {"..", ""}) {
            llvm::SmallString<256> candidate(bin);
            if (*up) llvm::sys::path::append(candidate, up);
            llvm::sys::path::append(candidate, "lib", "mcc51");
            llvm::SmallString<256> runtime(candidate);
            llvm::sys::path::append(runtime, "include", "mcc51", "dialect.h");
            if (llvm::sys::fs::exists(runtime)) {
                llvm::sys::path::remove_dots(candidate, true);
                return std::string(candidate);
            }
        }
        return std::string();
    }();
    return dir;
}

static std::string under(const char *a, const char *b = nullptr) {
    llvm::SmallString<256> p(supportDir());
    llvm::sys::path::append(p, a);
    if (b) llvm::sys::path::append(p, b);
    return std::string(p);
}

std::string runtimeBitcodeDir() { return under("runtime"); }
std::string runtimeIncludeDir() { return under("include"); }
std::string builtinIncludeDir() { return under("clang", "include"); }

std::string toolPath(const char *name, const char *envVar, const char *configured) {
    if (const char *e = std::getenv(envVar); e && *e) return e;
    std::string bundled = under("bin", name);
    if (!supportDir().empty() && llvm::sys::fs::can_execute(bundled)) return bundled;
    if (*configured && llvm::sys::fs::can_execute(configured)) return configured;
    if (auto found = llvm::sys::findProgramByName(name)) return *found;
    return std::string();
}

} // namespace mcc51

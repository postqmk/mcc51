// mcc51 command-line driver.
//
//   mcc51 -c [cpp options] file.c -o file.bc     compile one unit to bitcode
//   mcc51 -E [cpp options] file.c [-o file.i]    adapted preprocessed text
//   mcc51 link [options] a.bc b.bc ... -o fw.hex  whole-program build
#include "Profile.h"
#include "Config.h"
#include "Frontend.h"
#include "Link.h"

#include <llvm/Support/InitLLVM.h>
#include <llvm/Support/raw_ostream.h>

#include <cstring>
#include <string>
#include <vector>

using namespace mcc51;

static int usage() {
    llvm::errs() << "usage: mcc51 -c|-E [-D|-U|-I|-include|-iquote|-isystem ...] [-MMD -MF f -MT t -MP] file.c -o out\n"
                    "       mcc51 link [options] unit.bc... -o firmware.hex\n"
                    "       mcc51 --version\n";
    return 2;
}

static int compileMain(int argc, char **argv) {
    CompileOptions opts;
    bool mode = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto value = [&](std::string &dst) {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };
        auto joined = [&](const char *flag) {
            size_t n = std::strlen(flag);
            if (a.size() > n && a.compare(0, n, flag) == 0) {
                opts.cppArgs.push_back(flag);
                opts.cppArgs.push_back(a.substr(n));
                return true;
            }
            if (a == flag && i + 1 < argc) {
                opts.cppArgs.push_back(flag);
                opts.cppArgs.push_back(argv[++i]);
                return true;
            }
            return false;
        };
        if (a == "-c") {
            mode = true;
        } else if (a == "-E") {
            mode = true;
            opts.preprocessOnly = true;
        } else if (a == "-o") {
            if (!value(opts.output)) return usage();
        } else if (a == "-v") {
            opts.verbose = true;
        } else if (joined("-D") || joined("-U") || joined("-I")) {
        } else if (a == "-include" || a == "-iquote" || a == "-isystem" || a == "-idirafter") {
            if (i + 1 >= argc) return usage();
            opts.cppArgs.push_back(a);
            opts.cppArgs.push_back(argv[++i]);
        } else if (a == "-MMD" || a == "-MD") {
            // Clang -cc1 lists user headers unless -sys-header-deps is given.
            if (a == "-MD") opts.cppArgs.push_back("-sys-header-deps");
        } else if (a == "-MF") {
            if (!value(opts.depFile)) return usage();
        } else if (a == "-MT") {
            std::string t;
            if (!value(t)) return usage();
            opts.depTargets.push_back(t);
        } else if (a == "-MP") {
            opts.depPhony = true;
        } else if (a.rfind("-W", 0) == 0 || a.rfind("-std=", 0) == 0 ||
                   a == "-fno-builtin" || a.rfind("-ferror-limit", 0) == 0) {
            opts.ccArgs.push_back(a);
            if (a.rfind("-std=", 0) == 0) opts.cppArgs.push_back(a);
        } else if (a.rfind("-O", 0) == 0 || a == "-g") {
            // Optimization happens on the linked program.
        } else if (a[0] == '-' && a.size() > 1) {
            llvm::errs() << "mcc51: unsupported option " << a << "\n";
            return 2;
        } else if (opts.input.empty()) {
            opts.input = a;
        } else {
            llvm::errs() << "mcc51: more than one input: " << a << "\n";
            return 2;
        }
    }
    if (!mode || opts.input.empty() || (!opts.preprocessOnly && opts.output.empty())) return usage();
    return compile(opts);
}

int main(int argc, char **argv) {
    llvm::InitLLVM init(argc, argv);
    if (argc < 2) return usage();
    std::string cmd = argv[1];
    if (cmd == "--version") {
        llvm::outs() << "mcc51 " MCC51_VERSION " (LLVM " MCC51_LLVM_VERSION ")\n";
        return 0;
    }
    if (cmd == "link") return linkMain(argc - 1, argv + 1);
    if (cmd == "profile") return mcc51::profileMain(argc - 1, argv + 1);
    return compileMain(argc, argv);
}

// mcc51 link: whole-program build driver. See Link.h.
#include "Link.h"
#include "Config.h"
#include "Program.h"
#include "CodeGen/Backend.h"

#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>

#include <cstdlib>
#include <cstring>
#include <string>

using namespace llvm;

namespace mcc51 {

namespace {

int usage() {
    errs() << "usage: mcc51 link [--code-size N] [--xram-size N] [--pipeline P] [--emit-ir F]\n"
              "                  [--stop-after link|ir] [--keep-function NAME]... [-v]\n"
              "                  unit.bc... -o firmware.hex\n";
    return 2;
}

bool writeIR(Module &M, const std::string &path) {
    std::error_code ec;
    raw_fd_ostream os(path, ec, sys::fs::OF_Text);
    if (ec) {
        errs() << "mcc51: cannot write " << path << ": " << ec.message() << "\n";
        return false;
    }
    M.print(os, nullptr);
    return true;
}

} // namespace

int linkMain(int argc, char **argv) {
    ProgramOptions opts;
    opts.runtimeDir = MCC51_RUNTIME_DIR;
    std::string output, emitIR, stopAfter;
    std::string sdas = MCC51_SDAS, sdld = MCC51_SDLD;
    std::string inlineThreshold = std::to_string(kDefaultInlineThreshold);
    if (const char *e = getenv("MCC51_SDAS")) sdas = e;
    if (const char *e = getenv("MCC51_SDLD")) sdld = e;
    unsigned long codeSize = 0xc000, xramSize = 0x1000;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto value = [&](std::string &dst) {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };
        std::string v;
        if (a == "-o") {
            if (!value(output)) return usage();
        } else if (a == "--code-size" || a == "--xram-size") {
            if (!value(v)) return usage();
            (a == "--code-size" ? codeSize : xramSize) = std::stoul(v, nullptr, 0);
        } else if (a == "--pipeline") {
            if (!value(opts.pipeline)) return usage();
        } else if (a == "--runtime-dir") {
            if (!value(opts.runtimeDir)) return usage();
        } else if (a == "--sdas") {
            if (!value(sdas)) return usage();
        } else if (a == "--sdld") {
            if (!value(sdld)) return usage();
        } else if (a == "--keep-function") {
            if (!value(v)) return usage();
            opts.keepFunctions.push_back(v);
        } else if (a == "--inline-threshold") {
            if (!value(inlineThreshold)) return usage();
        } else if (a == "--emit-ir") {
            if (!value(emitIR)) return usage();
        } else if (a == "--stop-after") {
            if (!value(stopAfter)) return usage();
        } else if (a == "-v") {
            opts.verbose = true;
        } else if (a[0] == '-') {
            errs() << "mcc51 link: unsupported option " << a << "\n";
            return 2;
        } else {
            opts.inputs.push_back(a);
        }
    }
    if (opts.inputs.empty() || (output.empty() && stopAfter.empty())) return usage();

    // The inliner reads its threshold from LLVM's option registry.
    std::string thresholdOpt = "-inline-threshold=" + inlineThreshold;
    const char *llvmArgs[] = {"mcc51", thresholdOpt.c_str()};
    cl::ParseCommandLineOptions(2, llvmArgs);

    LLVMContext ctx;
    Program program(ctx);
    if (!program.load(opts)) return 1;
    program.internalize();
    program.prepare();
    if (stopAfter == "link") {
        if (!emitIR.empty() && !writeIR(program.module(), emitIR)) return 1;
        return program.verify(true) ? 0 : 1;
    }
    if (!program.verify(false)) return 1;
    if (!program.optimize(opts.pipeline)) return 1;
    if (!program.lowerLibcalls(opts.pipeline)) return 1;
    bool ok = program.verify(true);
    if (!emitIR.empty() && !writeIR(program.module(), emitIR)) return 1;
    if (!ok) return 1;
    if (stopAfter == "ir") return 0;
    BackendOptions bopts;
    bopts.output = output;
    bopts.codeSize = unsigned(codeSize);
    bopts.xramSize = unsigned(xramSize);
    bopts.sdas = sdas;
    bopts.sdld = sdld;
    bopts.verbose = opts.verbose;
    return generateProgram(program.module(), bopts) ? 0 : 1;
}

} // namespace mcc51

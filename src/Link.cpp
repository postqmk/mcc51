// mcc51 link: whole-program build driver. See Link.h.
#include "Link.h"
#include "Config.h"
#include "Paths.h"
#include "Program.h"
#include "CodeGen/Backend.h"

#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SHA256.h>
#include <llvm/Support/FormatVariadic.h>
#include <llvm/Support/raw_ostream.h>

#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <tuple>

using namespace llvm;

namespace mcc51 {

namespace {

int usage() {
    errs() << "usage: mcc51 link [--code-size N] [--xram-size N] [--pipeline P] [--emit-ir F]\n"
              "                  [--stop-after link|ir] [--keep-function NAME]... [--inline-function NAME]...\n"
              "                  [--inline-threshold N] [--no-inline-hot]\n"
              "                  [--no-peephole] [--no-outline] [--no-promote-data]\n"
              "                  [--no-paged-jumps] [--demote-all] [--outline-all] [-v]\n"
              "                  [--profile F] [--profile-map F]\n"
              "                  [-mcpu=8051|sh68f90] [-mno-xpage] [-mno-movx-gap]\n"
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

std::string fileSha256(const std::string &path) {
    auto buf = MemoryBuffer::getFile(path);
    return buf ? toHex(SHA256::hash(arrayRefFromStringRef((*buf)->getBuffer())), true) : "";
}

// A unit whose code all moved into other units writes no module. Remove
// what an earlier build wrote in its place, so that tools reading listings
// from the object tree never find a stale copy beside the bitcode.
void removeStaleModules(const Program &program, const BackendResult &result) {
    std::set<std::string> written;
    for (const LinkedModule &m : result.linked) written.insert(m.asmFile);
    for (const UnitRecord &u : program.units()) {
        if (u.runtime || !StringRef(u.bitcode).ends_with(".bc")) continue;
        std::string base = u.bitcode.substr(0, u.bitcode.size() - 3);
        if (written.count(base + ".asm")) continue;
        for (const char *ext : {".asm", ".lst", ".rel", ".rst", ".sym"}) sys::fs::remove(base + ext);
    }
}

// <output base>.mcc51.json: the proof that mcc51 generated every unit. It
// lists each bitcode module with the frontend that stamped it and every
// module sdld received, all of them assembly written by this backend.
bool writeStamp(const std::string &output, const Program &program, const BackendResult &result,
                const CpuProfile &cpu) {
    std::string base = output;
    if (StringRef(base).ends_with(".hex")) base.resize(base.size() - 4);
    json::Array units, modules;
    for (const UnitRecord &u : program.units())
        units.push_back(json::Object{{"bitcode", u.bitcode},
                                     {"source", u.source},
                                     {"frontend", u.frontend},
                                     {"producer", u.producer},
                                     {"runtime", u.runtime},
                                     {"sha256", u.sha256}});
    for (const LinkedModule &m : result.linked) {
        // The first line names the generator; the backend writes it.
        std::string first;
        if (auto buf = MemoryBuffer::getFile(m.asmFile)) first = (*buf)->getBuffer().split('\n').first.str();
        modules.push_back(json::Object{{"asm", m.asmFile}, {"rel", m.relFile}, {"header", first}});
    }
    json::Array direct;
    for (const auto &d : result.direct)
        direct.push_back(json::Object{{"symbol", d.symbol},
                                      {"unit", d.unit},
                                      {"space", d.bit ? "bit" : "data"},
                                      {"address", d.address},
                                      {"size", d.size}});
    json::Object stamp{{"compiler", "mcc51 " MCC51_VERSION " (LLVM " MCC51_LLVM_VERSION ")"},
                       {"output", output},
                       {"cpu", cpu.name},
                       {"xpage", cpu.xpage},
                       {"sha256", fileSha256(output)},
                       {"units", std::move(units)},
                       {"linked", std::move(modules)},
                       {"iram", json::Object{{"frames", json::Array{result.frameBase, result.frameEnd}},
                                             {"stack_start", result.stackStart},
                                             {"stack_need", result.stackNeed},
                                             {"peak", result.stackStart + result.stackNeed}}},
                       {"xovl", result.xovlSize},
                       {"direct", std::move(direct)}};
    std::error_code ec;
    raw_fd_ostream os(base + ".mcc51.json", ec, sys::fs::OF_Text);
    if (ec) {
        errs() << "mcc51: cannot write " << base << ".mcc51.json: " << ec.message() << "\n";
        return false;
    }
    os << formatv("{0:2}", json::Value(std::move(stamp))) << "\n";
    return true;
}

} // namespace

int linkMain(int argc, char **argv) {
    ProgramOptions opts;
    if (supportDir().empty()) {
        errs() << "mcc51: cannot find lib/mcc51 beside the executable\n";
        return 1;
    }
    opts.runtimeDir = runtimeBitcodeDir();
    std::string output, emitIR, stopAfter, profilePath, profileMap;
    std::string sdas = toolPath("sdas8051", "MCC51_SDAS", MCC51_SDAS);
    std::string sdld = toolPath("sdld", "MCC51_SDLD", MCC51_SDLD);
    std::string inlineThreshold = std::to_string(kDefaultInlineThreshold);
    bool peephole = true, promoteData = true, pagedJumps = true, demoteAll = false;
    bool outline = true, outlineAll = false, inlineHot = true;
    CpuProfile cpu = kCpuProfiles[0]; // -mcpu
    bool disableXpage = false, disableMovxGap = false;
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
        } else if (a == "--inline-function") {
            if (!value(v)) return usage();
            opts.inlineFunctions.push_back(v);
        } else if (a == "--inline-threshold") {
            if (!value(inlineThreshold)) return usage();
        } else if (a == "--emit-ir") {
            if (!value(emitIR)) return usage();
        } else if (a == "--stop-after") {
            if (!value(stopAfter)) return usage();
        } else if (a == "-mno-xpage") {
            disableXpage = true;
        } else if (a == "-mno-movx-gap") {
            disableMovxGap = true;
        } else if (a == "--no-peephole") {
            peephole = false;
        } else if (a == "--no-paged-jumps") {
            pagedJumps = false;
        } else if (a == "--no-outline") {
            outline = false;
        } else if (a == "--outline-all") {
            outlineAll = true;
        } else if (a == "--no-inline-hot") {
            inlineHot = false;
        } else if (a == "--profile") {
            if (!value(profilePath)) return usage();
        } else if (a == "--profile-map") {
            if (!value(profileMap)) return usage();
        } else if (a == "--no-promote-data") {
            promoteData = false;
        } else if (a == "--demote-all") {
            demoteAll = true;
        } else if (a == "-v") {
            opts.verbose = true;
        } else if (StringRef(a).starts_with("-mcpu=")) {
            const CpuProfile *profile = findCpu(a.substr(6));
            if (!profile) {
                errs() << "mcc51 link: unknown CPU '" << a.substr(6) << "'; known:";
                for (const CpuProfile &p : kCpuProfiles) errs() << " " << p.name;
                errs() << "\n";
                return 2;
            }
            cpu = *profile;
        } else if (a[0] == '-') {
            errs() << "mcc51 link: unsupported option " << a << "\n";
            return 2;
        } else {
            opts.inputs.push_back(a);
        }
    }
    if (opts.inputs.empty() || (output.empty() && stopAfter.empty())) return usage();

    // The inliner reads its thresholds from LLVM's option registry. An image
    // to profile gets the same calls as one built with its profile, or the
    // profile would lack the counts to choose them by.
    const bool usesProfile = inlineHot && !profilePath.empty() && profileMap.empty();
    const bool fewCopies = usesProfile || !profileMap.empty();
    std::string thresholdOpt = "-inline-threshold=" + inlineThreshold;
    std::string keywordOpt =
        "-inlinehint-threshold=" + std::to_string(fewCopies ? kProfiledInlineKeywordThreshold : kInlineKeywordThreshold);
    const char *llvmArgs[] = {"mcc51", thresholdOpt.c_str(), keywordOpt.c_str()};
    cl::ParseCommandLineOptions(3, llvmArgs);

    LLVMContext ctx;
    Program program(ctx);
    if (disableXpage) cpu.xpage = false;
    if (disableMovxGap) cpu.movxGap = false;
    program.setCpu(&cpu);
    Profile profile;
    if (!profilePath.empty() && !profile.read(profilePath)) return 1;
    if (!program.load(opts)) return 1;
    if (std::vector<std::string> changed = profile.dropChanged(program.sources()); !changed.empty()) {
        errs() << "mcc51: note: " << profilePath << " is older than " << changed.size()
               << (changed.size() == 1 ? " function" : " functions");
        for (size_t i = 0; i < changed.size() && (i < 8 || opts.verbose); ++i) errs() << (i ? ", " : ": ") << changed[i];
        errs() << (changed.size() > 8 && !opts.verbose ? ", ...\n" : "\n");
    }
    if (usesProfile) program.setProfile(&profile);
    program.internalize();
    program.prepare();
    if (stopAfter == "link") {
        if (!emitIR.empty() && !writeIR(program.module(), emitIR)) return 1;
        return program.verify(true) ? 0 : 1;
    }
    if (!program.verify(false)) return 1;
    if (!program.optimize(opts.pipeline)) return 1;
    if (!program.lowerLibcalls(opts.pipeline)) return 1;
    if (!program.finish(opts.pipeline)) return 1;
    bool ok = program.verify(true);
    if (!emitIR.empty() && !writeIR(program.module(), emitIR)) return 1;
    if (!ok) return 1;
    if (stopAfter == "ir") return 0;
    for (auto [tool, path, env] : {std::tuple{"sdas8051", &sdas, "MCC51_SDAS"}, {"sdld", &sdld, "MCC51_SDLD"}})
        if (path->empty()) {
            errs() << "mcc51: cannot find SDCC's " << tool << "; install SDCC or set " << env << "\n";
            return 1;
        }
    BackendOptions bopts;
    bopts.output = output;
    bopts.codeSize = unsigned(codeSize);
    bopts.xramSize = unsigned(xramSize);
    bopts.sdas = sdas;
    bopts.sdld = sdld;
    bopts.verbose = opts.verbose;
    bopts.peephole = peephole;
    bopts.pagedJumps = pagedJumps;
    bopts.outline = outline;
    bopts.outlineAll = outlineAll;
    bopts.promoteData = promoteData;
    bopts.demoteAll = demoteAll;
    bopts.cpu = &cpu;
    bopts.sources = &program.sources();
    bopts.profile = profilePath.empty() ? nullptr : &profile;
    bopts.profileMap = profileMap;
    BackendResult result;
    if (!generateProgram(program.module(), bopts, &result)) return 1;
    removeStaleModules(program, result);
    return writeStamp(output, program, result, cpu) ? 0 : 1;
}

} // namespace mcc51

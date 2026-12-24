#include "Profile.h"

#include <llvm/ADT/StringExtras.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Format.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <functional>

using namespace llvm;

namespace mcc51 {

namespace {

constexpr const char *kProfileHeader = "mcc51 profile 1";

std::string position(const DILocation *L) {
    int line = int(L->getLine()) - int(L->getScope()->getSubprogram()->getLine());
    return std::to_string(line) + "." + std::to_string(L->getColumn());
}

bool fail(const std::string &path, size_t line, const std::string &what) {
    errs() << "mcc51: " << path;
    if (line) errs() << ":" << line;
    errs() << ": " << what << "\n";
    return false;
}

bool readLines(const std::string &path, std::unique_ptr<MemoryBuffer> &buffer, SmallVectorImpl<StringRef> &lines) {
    auto file = MemoryBuffer::getFile(path);
    if (!file) return fail(path, 0, file.getError().message());
    buffer = std::move(*file);
    buffer->getBuffer().split(lines, '\n');
    for (StringRef &l : lines) l = l.rtrim();
    return true;
}

} // namespace

std::map<const BasicBlock *, std::string> nameBlocks(const Module &M, const Sources &sources) {
    std::map<const BasicBlock *, std::string> names;
    for (const Function &F : M) {
        // The linker numbers static functions that share a name; the source
        // name does not depend on that. Clones for handlers keep their suffix.
        std::string root = F.getName().str();
        if (const SourceFunction *S = sources.find(F.getSubprogram())) {
            size_t clone = root.find(".isr");
            root = S->name + (clone == std::string::npos ? "" : root.substr(clone));
        }
        std::map<std::string, unsigned> seen;
        for (const BasicBlock &BB : F)
            for (const Instruction &I : BB) {
                const DILocation *L = I.getDebugLoc();
                if (isa<PHINode>(I) || !L || !L->getLine()) continue;
                std::string name = position(L);
                bool known = true;
                for (const DILocation *at = L; const DILocation *call = at->getInlinedAt(); at = call) {
                    const SourceFunction *S = sources.find(at->getScope()->getSubprogram());
                    known &= S != nullptr;
                    if (S) name = position(call) + ":" + S->name + "/" + name;
                }
                if (!known) continue;
                name = root + "/" + name;
                if (unsigned n = ++seen[name]; n > 1) name += "#" + std::to_string(n);
                names[&BB] = name;
                break;
            }
    }
    return names;
}

std::optional<double> Profile::runs(const std::string &block) const {
    auto it = runs_.find(block);
    return it == runs_.end() ? std::nullopt : std::optional<double>(it->second);
}

std::vector<std::string> Profile::dropChanged(const Sources &sources) {
    std::set<std::string> changed;
    for (const auto &[id, S] : sources.all())
        if (auto it = hashes_.find(S.name); it != hashes_.end() && !it->second.count(S.hash)) changed.insert(S.name);
    if (!changed.empty())
        std::erase_if(runs_, [&](const auto &entry) {
            SmallVector<StringRef> parts;
            StringRef(entry.first).split(parts, '/');
            if (changed.count(parts.front().split(".isr").first.str())) return true;
            return std::any_of(parts.begin() + 1, parts.end(),
                               [&](StringRef p) { return changed.count(p.split(':').second.str()) != 0; });
        });
    return {changed.begin(), changed.end()};
}

// The file is a tree. Functions with their hashes come first. Then follow
// the functions code is in, indented below each its positions by rate, and
// the calls inlined there with the same below them.
bool Profile::write(const std::string &path) const {
    std::error_code ec;
    raw_fd_ostream os(path, ec, sys::fs::OF_Text);
    if (ec) return fail(path, 0, ec.message());
    os << kProfileHeader << "\nfunctions\n";
    for (const auto &[name, hashes] : hashes_) os << " " << name << " " << join(hashes, " ") << "\n";
    os << "runs per pass\n";
    struct Node {
        std::map<std::string, std::vector<std::string>> rates;
        std::map<std::string, Node> calls;
    } root;
    for (const auto &[block, runs] : runs_) {
        SmallVector<StringRef> parts;
        StringRef(block).split(parts, '/');
        Node *n = &root;
        for (size_t i = 0; i + 1 < parts.size(); ++i) n = &n->calls[parts[i].str()];
        std::string rate;
        raw_string_ostream(rate) << format("%.3g", runs);
        n->rates[rate].push_back(parts.back().str());
    }
    std::function<void(const Node &, unsigned)> print = [&](const Node &n, unsigned depth) {
        for (const auto &[rate, blocks] : n.rates) os.indent(depth) << rate << " " << join(blocks, " ") << "\n";
        for (const auto &[call, below] : n.calls) {
            os.indent(depth) << call << "\n";
            print(below, depth + 1);
        }
    };
    print(root, 0);
    return true;
}

bool Profile::read(const std::string &path) {
    std::unique_ptr<MemoryBuffer> buffer;
    SmallVector<StringRef> lines;
    if (!readLines(path, buffer, lines)) return false;
    if (lines.front() != kProfileHeader) return fail(path, 1, std::string("not a profile (expected '") + kProfileHeader + "')");
    size_t i = 1;
    if (i >= lines.size() || lines[i++] != "functions") return fail(path, 2, "expected 'functions'");
    for (; i < lines.size() && lines[i].starts_with(" "); ++i) {
        SmallVector<StringRef> words;
        lines[i].split(words, ' ', -1, false);
        if (words.size() < 2) return fail(path, i + 1, "expected a function and its hashes");
        for (size_t k = 1; k < words.size(); ++k) hashes_[words[0].str()].insert(words[k].str());
    }
    if (i >= lines.size() || lines[i++] != "runs per pass") return fail(path, i, "expected 'runs per pass'");
    std::vector<std::string> above;
    for (; i < lines.size(); ++i) {
        if (lines[i].empty()) continue;
        StringRef line = lines[i].ltrim(' ');
        size_t depth = lines[i].size() - line.size();
        if (depth > above.size()) return fail(path, i + 1, "indented too far");
        above.resize(depth);
        auto [first, rest] = line.split(' ');
        if (rest.empty()) {
            above.push_back((depth ? above.back() + "/" : "") + first.str());
            continue;
        }
        double runs;
        if (!depth || first.getAsDouble(runs) || !(runs >= 0)) return fail(path, i + 1, "expected a rate and positions");
        SmallVector<StringRef> blocks;
        rest.split(blocks, ' ', -1, false);
        for (StringRef b : blocks) runs_[above.back() + "/" + b.str()] = runs;
    }
    return true;
}

bool Profile::add(const std::string &map, const std::string &counts) {
    std::unique_ptr<MemoryBuffer> mapFile, countFile;
    SmallVector<StringRef> lines;
    if (!readLines(counts, countFile, lines)) return false;
    std::map<unsigned, double> count;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].empty()) continue;
        auto [address, number] = lines[i].split(' ');
        unsigned at;
        double n;
        if (address.getAsInteger(16, at) || number.trim().getAsDouble(n) || !(n >= 0))
            return fail(counts, i + 1, "expected a hexadecimal address and a count");
        count[at] += n;
    }
    lines.clear();
    if (!readLines(map, mapFile, lines)) return false;
    double passes = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].empty()) continue;
        SmallVector<StringRef> words;
        lines[i].split(words, ' ');
        unsigned at;
        if (words.size() == 3 && words[0] == "function") {
            hashes_[words[1].str()].insert(words[2].str());
        } else if (words.size() == 2 && words[0] == "pass" && !words[1].getAsInteger(16, at)) {
            passes = count[at];
            if (passes <= 0) return fail(counts, 0, "main's loop did not run (no count at " + words[1].str() + ")");
        } else if (words.size() == 3 && words[0] == "block" && !words[1].getAsInteger(16, at) && passes > 0) {
            double &runs = runs_[words[2].str()];
            runs = std::max(runs, count[at] / passes);
        } else {
            return fail(map, i + 1, "not a line of a profile map");
        }
    }
    if (passes <= 0) return fail(map, 0, "not a profile map");
    return true;
}

int profileMain(int argc, char **argv) {
    std::string output;
    std::vector<StringRef> runs;
    for (int i = 1; i < argc; ++i) {
        StringRef a = argv[i];
        if (a == "-o" && i + 1 < argc) output = argv[++i];
        else if (!a.starts_with("-") && a.contains(':')) runs.push_back(a);
        else output.clear(), runs.clear(), i = argc;
    }
    if (output.empty() || runs.empty()) {
        errs() << "usage: mcc51 profile -o FILE MAP:COUNTS...\n";
        return 2;
    }
    Profile profile;
    for (StringRef run : runs) {
        auto [map, counts] = run.split(':');
        if (!profile.add(map.str(), counts.str())) return 1;
    }
    return profile.write(output) ? 0 : 1;
}

} // namespace mcc51

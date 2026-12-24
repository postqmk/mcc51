#include "CodeGen/Outline.h"
#include "CodeGen/Emit.h"

#include <llvm/Support/SuffixTree.h>

#include <algorithm>
#include <map>
#include <queue>
#include <tuple>

using namespace mcc51::mir;

namespace mcc51 {

namespace {

// Bytes that a site must save for each run per pass of the event loop. On
// the SH68F90 a call and return take 15 clocks, about 0.17% of an RK87
// scan pass, so this asks for some 200 bytes per percent of scan rate.
constexpr double kBytesPerRun = 32;
// Bytes that any site must save on top, because the estimate can be wrong:
// code that looks rare but runs all the time is not worth one byte.
constexpr double kDoubtBytes = 1;
// lcall. Which sites become acall is only known after linking.
constexpr int kCallBytes = 3;

struct Token {
    unsigned id;
    int func, block, inst, size;
    double runs;
};

// A repeated run of tokens. value is what it saves after paying for time.
struct Candidate {
    double value;
    unsigned length;
    std::vector<unsigned> starts;
};
struct Worse {
    bool operator()(const Candidate &x, const Candidate &y) const {
        // Ties go to the longer run, then to the one that comes first.
        return std::tie(x.value, x.length, y.starts.front()) < std::tie(y.value, y.length, x.starts.front());
    }
};

} // namespace

std::vector<Fragment> outlineFragments(Context &C, const std::vector<Function *> &funcs,
                                       const std::function<bool(const Inst &)> &movable, bool anyTime) {
    // Every instruction of the program as a number. Those that must stay
    // get a number of their own, so no repeat contains them.
    std::vector<Token> tokens;
    std::vector<bool> endsInCall;
    std::map<std::string, unsigned> ids;
    unsigned unique = ~0u - 2; // the last two are reserved by SuffixTree
    for (size_t f = 0; f < funcs.size(); ++f) {
        if (!funcs[f]) continue;
        const Function &MF = *funcs[f];
        for (size_t b = 0; b < MF.blocks.size(); ++b)
            for (size_t i = 0; i < MF.blocks[b].insts.size(); ++i) {
                const Inst &I = MF.blocks[b].insts[i];
                Token t{0, int(f), int(b), int(i), 0, MF.blocks[b].runs};
                if (movable(I)) {
                    std::string text = instText(C, MF, I);
                    if (text.empty()) continue; // a move to itself
                    t.size = instSize(C, MF, I);
                    t.id = ids.emplace(text, unsigned(ids.size())).first->second;
                } else {
                    t.id = --unique;
                }
                tokens.push_back(t);
                endsInCall.push_back(I.op == Op::LCALL);
            }
    }
    tokens.push_back({--unique, -1, 0, 0, 0, 0});

    std::vector<bool> used(tokens.size(), false);
    // Keep the sites that pay, without overlaps, and price the fragment.
    auto price = [&](Candidate &c) {
        int body = 0;
        for (unsigned k = 0; k < c.length; ++k) body += tokens[c.starts.front() + k].size;
        std::vector<unsigned> keep;
        // A ret follows, unless a last call becomes a jump.
        double value = -(body + (endsInCall[c.starts.front() + c.length - 1] ? 0 : 1));
        unsigned end = 0;
        for (unsigned s : c.starts) {
            double site = body - kCallBytes - (anyTime ? 0 : kDoubtBytes + kBytesPerRun * tokens[s].runs);
            if (s < end || site <= 0) continue;
            if (std::find(used.begin() + s, used.begin() + s + c.length, true) != used.begin() + s + c.length) continue;
            keep.push_back(s);
            value += site;
            end = s + c.length;
        }
        c.starts = std::move(keep);
        c.value = value;
        return c.starts.size() > 1 && value > 0;
    };

    struct Site {
        unsigned start, length;
        int fragment;
    };
    std::vector<Fragment> out;
    std::vector<Site> sites;
    // The best repeat first. Taking it can split others, whose parts are
    // found by looking again.
    for (bool again = true; again;) {
        again = false;
        std::vector<unsigned> text;
        for (const Token &t : tokens) text.push_back(t.id);
        llvm::SuffixTree tree(text, /*OutlinerLeafDescendants=*/true);
        std::priority_queue<Candidate, std::vector<Candidate>, Worse> queue;
        for (const auto &r : tree) {
            Candidate c{0, r.Length, {r.StartIndices.begin(), r.StartIndices.end()}};
            std::sort(c.starts.begin(), c.starts.end());
            if (price(c)) queue.push(std::move(c));
        }
        while (!queue.empty()) {
            Candidate c = queue.top();
            queue.pop();
            double before = c.value;
            if (!price(c)) continue;
            if (c.value < before) {
                queue.push(std::move(c));
                continue;
            }
            Fragment F;
            const Token &first = tokens[c.starts.front()];
            const Function &from = *funcs[size_t(first.func)];
            F.MF.name = "__mcc51_of" + std::to_string(out.size());
            F.MF.locs = from.locs;
            F.MF.numVRegs = from.numVRegs;
            F.MF.slotBase = from.slotBase;
            F.MF.bank = from.bank;
            F.sym = C.intern(F.MF.name);
            Block B;
            int body = 0;
            for (unsigned k = 0; k < c.length; ++k) {
                const Token &t = tokens[c.starts.front() + k];
                B.insts.push_back(from.blocks[size_t(t.block)].insts[size_t(t.inst)]);
                body += t.size;
            }
            bool jumps = B.insts.back().op == Op::LCALL;
            if (jumps) B.insts.back().op = Op::LJMP;
            else B.insts.push_back(Inst(Op::RET));
            F.MF.blocks.push_back(std::move(B));
            std::map<int, int> perFunction;
            int most = 0;
            for (unsigned s : c.starts) {
                sites.push_back({s, c.length, int(out.size())});
                int n = ++perFunction[tokens[s].func];
                if (n > most) most = n, F.after = tokens[s].func;
                for (unsigned k = 0; k < c.length; ++k) used[s + k] = true, tokens[s + k].id = --unique;
            }
            F.sites = unsigned(c.starts.size());
            F.saved = int(F.sites) * (body - kCallBytes) - body - (jumps ? 0 : 1);
            out.push_back(std::move(F));
            again = true;
        }
    }

    // Replace the sites from the back, so positions stay valid.
    std::sort(sites.begin(), sites.end(), [](const Site &x, const Site &y) { return x.start > y.start; });
    for (const Site &s : sites) {
        const Token &a = tokens[s.start], &z = tokens[s.start + s.length - 1];
        auto &insts = funcs[size_t(a.func)]->blocks[size_t(a.block)].insts;
        Inst call(Op::LCALL, Operand::func(out[size_t(s.fragment)].sym));
        call.src = insts[size_t(a.inst)].src;
        insts.erase(insts.begin() + a.inst + 1, insts.begin() + z.inst + 1);
        insts[size_t(a.inst)] = std::move(call);
    }
    return out;
}

} // namespace mcc51

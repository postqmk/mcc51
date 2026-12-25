#include "CodeGen/Outline.h"
#include "CodeGen/Emit.h"
#include "CodeGen/Peephole.h"

#include <llvm/Support/SuffixTree.h>
#include <llvm/IR/IntrinsicInst.h>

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

// A tail site adds only a jump (5 clocks). So does a fragment whose
// last call becomes a jump: the callee returns to the original caller.
constexpr double kJumpTime = 1.0 / 3;

struct Token {
    unsigned id;
    int func, block, inst, size;
    double runs;
    bool atEnd = false;
    bool call = false; // a call, or a jump to a function that returns for this one
    int leaves = -1;   // bytes of the return that follows: 1 for a ret, 0 for that
                       // of a jump; -1 if the code goes on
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

// Look backwards from each direct call. Equal instruction sequences can
// become another entry just before the callee, falling into its body.
// Each site still executes exactly one call (or tail jump). Do this
// before ordinary outlining, which would charge another call and return.
static std::vector<Fragment> shareEntries(Context &C, const std::vector<Function *> &funcs,
                                          const std::function<bool(const Inst &)> &movable) {
    struct Site {
        Function *caller;
        Block *block;
        size_t first, call;
    };
    // Each node represents one instruction followed by its parent's
    // sequence. A path from a node to the root fits before the function.
    struct Node {
        size_t parent = 0;
        int bytes = 0, saved = 0;
        std::vector<Site> sites;
    };
    struct Tree {
        std::vector<Node> nodes{1};
        std::map<std::pair<size_t, std::string>, size_t> children;
    };
    std::map<int, size_t> bySym;
    for (size_t f = 0; f < funcs.size(); ++f)
        if (funcs[f]) bySym[C.intern(funcs[f]->name)] = f;
    std::vector<Tree> trees(funcs.size());
    for (Function *MF : funcs) {
        if (!MF) continue;
        for (auto &B : MF->blocks) {
            auto &v = B.insts;
            for (size_t i = 0; i < v.size(); ++i) {
                const Inst &call = v[i];
                if ((call.op != Op::LCALL && call.op != Op::LJMP) || call.a.kind != Operand::Func || !call.uses)
                    continue;
                auto it = bySym.find(call.a.sym);
                if (it == bySym.end()) continue;
                Inst check = call;
                check.op = Op::LCALL;
                if (!movable(check)) continue;
                auto &tree = trees[it->second];
                size_t parent = 0;
                // Bound the search even in very long straight-line blocks.
                for (size_t j = i; j > 0 && i - j < 24;) {
                    const Inst &I = v[--j];
                    // Only prepare registers. Keep stores and calls in place.
                    if (I.op == Op::LCALL || !movable(I) ||
                        !(I.a.isVReg() || I.a.kind == Operand::Reg || I.a.kind == Operand::Dptr)) break;
                    std::string op = instText(C, *MF, I);
                    if (op.empty()) continue;
                    auto [child, fresh] = tree.children.emplace(std::make_pair(parent, op), tree.nodes.size());
                    if (fresh) tree.nodes.push_back({parent, instSize(C, *MF, I), 0, {}});
                    parent = child->second;
                    tree.nodes[parent].sites.push_back({MF, &B, j, i});
                }
            }
        }
    }

    std::vector<Fragment> entries;
    std::vector<std::pair<Site, int>> edits;
    for (size_t f = 0; f < trees.size(); ++f) {
        auto &nodes = trees[f].nodes;
        size_t best = 0;
        for (size_t i = 1; i < nodes.size(); ++i) {
            Node &n = nodes[i];
            n.saved = nodes[n.parent].saved + n.bytes * (int(n.sites.size()) - 1);
            if (n.saved > nodes[best].saved) best = i;
        }
        if (nodes[best].saved < 2) continue;
        // Walk from the longest match to the shortest. Place a new
        // label only where additional callers join the sequence.
        std::set<const Inst *> redirected;
        for (size_t i = best; i;) {
            auto &E = entries.emplace_back();
            E.before = int(f);
            E.MF.name = funcs[f]->name + "$args" + std::to_string(i);
            E.sym = C.intern(E.MF.name);
            auto &n = nodes[i];
            const Site &s = n.sites.front();
            E.MF.locs = s.caller->locs;
            E.MF.numVRegs = s.caller->numVRegs;
            E.MF.slotBase = s.caller->slotBase;
            E.MF.bank = s.caller->bank;
            auto &code = E.MF.blocks.emplace_back().insts;
            do {
                const Site &part = nodes[i].sites.front();
                code.push_back(part.block->insts[part.first]);
                i = nodes[i].parent;
            } while (i && nodes[i].sites.size() == n.sites.size());
            E.saved = n.saved - nodes[i].saved;
            for (auto site : n.sites)
                if (redirected.insert(&site.block->insts[site.call]).second) {
                    edits.push_back({site, E.sym});
                    ++E.sites;
                }
        }
    }
    // A match cannot cross another call. Apply from right to left.
    std::sort(edits.begin(), edits.end(), [](const auto &a, const auto &b) { return a.first.call > b.first.call; });
    for (auto &[s, sym] : edits) {
        auto &v = s.block->insts;
        v[s.call].a.sym = sym;
        v.erase(v.begin() + s.first, v.begin() + s.call);
    }
    return entries;
}

} // namespace

// Treat the save, copy loop and restore as a single candidate. A DJNZ
// back edge can travel with its private label. No other branch may
// enter either the loop or its restore.
static void sharePageCopies(Context &C, const std::vector<Function *> &funcs, std::vector<Fragment> &out,
                            const std::function<bool(const Inst &)> &movable, bool anyTime) {
    struct Site { int func; size_t block, setup; };
    struct Group {
        Fragment fragment;
        std::vector<Site> sites;
        double value = 0;
    };
    std::map<std::string, Group> groups;
    for (size_t f = 0; f < funcs.size(); ++f) {
        if (!funcs[f]) continue;
        const Function &MF = *funcs[f];
        std::map<int, unsigned> refs;
        for (auto &B : MF.blocks)
            for (auto &I : B.insts) {
                if (I.op == Op::LABEL) continue;
                for (auto o : {I.a, I.b, I.c})
                    if (o.kind == Operand::Label) ++refs[o.value];
                for (auto o : I.srcs)
                    if (o.kind == Operand::Label) ++refs[o.value];
            }
        for (size_t b = 1; b + 1 < MF.blocks.size(); ++b) {
            const Block &loop = MF.blocks[b], &before = MF.blocks[b - 1], &after = MF.blocks[b + 1];
            const auto &ins = loop.insts, &pre = before.insts;
            Operand label = Operand::label(loop.label);
            if (ins.size() < 3 || ins.front().op != Op::LABEL || ins.front().a != label ||
                ins.back().op != Op::DJNZ || ins.back().b != label || pre.empty()) continue;
            const auto *copy = llvm::dyn_cast_or_null<llvm::MemCpyInst>(ins.back().src);
            if (!copy || copy->isVolatile()) continue;
            bool jumps = pre.back().op == Op::SJMP && pre.back().a == label;
            if (refs[loop.label] != 1u + jumps || refs[after.label]) continue;
            // Selector::copyLoop emits four moves setting up XPAGE,
            // R0 and the count. Check the source's no-outline flag
            // on the R0 move (the XPAGE moves alone are immovable).
            size_t setup = 4 + jumps;
            if (pre.size() < setup || after.insts.size() < 2) continue;
            auto begin = pre.end() - long(setup);
            if (begin->b != Operand::dir(kSfrXpage) || !begin[2].a.isReg(R0) || !movable(begin[2]) ||
                after.insts[0].op != Op::LABEL || after.insts[1].a != Operand::dir(kSfrXpage)) continue;
            Function part;
            part.locs = MF.locs;
            part.slotBase = MF.slotBase;
            part.bank = MF.bank;
            part.numVRegs = MF.numVRegs;
            auto &body = part.blocks.emplace_back().insts;
            body.insert(body.end(), begin, begin + 4);
            body.insert(body.end(), ins.begin(), ins.end());
            body.push_back(after.insts[1]);
            if (!std::all_of(body.begin(), body.end(), [&](const Inst &I) { return I.src == copy; }) ||
                !std::all_of(body.begin(), body.begin() + 4, [](const Inst &I) { return I.op == Op::MOV; }) ||
                body.back().op != Op::MOV ||
                !std::all_of(ins.begin() + 1, ins.end() - 1, [&](const Inst &I) {
                    return (I.op == Op::MOVX || I.op == Op::INC || I.op == Op::MOVC || I.op == Op::CLR) && movable(I);
                })) continue;
            // Compare actual allocated instructions with the local
            // label renumbered identically at every site.
            body[4].a = body[body.size() - 2].b = Operand::label(0);
            int bytes = 0;
            for (const Inst &I : body) bytes += instSize(C, part, I);
            double gain = bytes - kCallBytes - (anyTime ? 0 : kDoubtBytes + kBytesPerRun * before.runs);
            if (gain <= 0) continue;
            body.emplace_back(Op::RET);
            std::set<int> syms;
            Group &g = groups[emitFunctionBody(C, part, syms)];
            if (g.sites.empty()) {
                g.fragment.MF = std::move(part);
                g.fragment.after = int(f);
                g.fragment.saved = -bytes - 1;
                g.value = -bytes - 1;
            }
            g.sites.push_back({int(f), b, setup});
            g.fragment.saved += bytes - kCallBytes;
            g.value += gain;
        }
    }
    for (auto &[key, g] : groups) {
        if (g.sites.size() < 2 || g.value <= 0) continue;
        Fragment &F = g.fragment;
        F.MF.name = "__mcc51_of" + std::to_string(out.size());
        F.sym = C.intern(F.MF.name);
        F.sites = unsigned(g.sites.size());
        for (auto [f, b, setup] : g.sites) {
            auto &blocks = funcs[f]->blocks;
            // Adjacent copies may share a block. Remove the setup
            // relative to the end and the restore relative to the start.
            auto &from = blocks[b - 1].insts, &exit = blocks[b + 1].insts;
            from.erase(from.end() - long(setup), from.end());
            from.emplace_back(Op::LCALL, Operand::func(F.sym));
            blocks[b].insts.clear();
            exit.erase(exit.begin() + 1);
        }
        out.push_back(std::move(F));
    }
}

std::vector<Fragment> outlineFragments(Context &C, const std::vector<Function *> &funcs,
                                       const std::function<bool(const Inst &)> &movable, bool anyTime) {
    auto entries = shareEntries(C, funcs, movable);
    // Every instruction of the program as a number. Those that must stay
    // get a number of their own, so no repeat contains them.
    std::vector<Token> tokens;
    std::map<std::string, unsigned> ids;
    unsigned unique = ~0u - 2; // the last two are reserved by SuffixTree
    for (size_t f = 0; f < funcs.size(); ++f) {
        if (!funcs[f]) continue;
        const Function &MF = *funcs[f];
        for (size_t b = 0; b < MF.blocks.size(); ++b)
            for (size_t i = 0; i < MF.blocks[b].insts.size(); ++i) {
                Inst I = MF.blocks[b].insts[i];
                Token t{0, int(f), int(b), int(i), 0, MF.blocks[b].runs};
                // A tail call is a call and a return.
                if (I.op == Op::LJMP && I.a.kind == Operand::Func) I.op = Op::LCALL, t.leaves = 0;
                else if (i + 1 < MF.blocks[b].insts.size() && MF.blocks[b].insts[i + 1].op == Op::RET) t.leaves = 1;
                t.call = I.op == Op::LCALL;
                t.atEnd = t.leaves >= 0 && b + 1 == MF.blocks.size() &&
                          i + 1 + t.leaves == MF.blocks[b].insts.size();
                if (movable(I)) {
                    std::string text = instText(C, MF, I);
                    if (text.empty()) continue; // a move to itself
                    t.size = instSize(C, MF, I);
                    t.id = ids.emplace(text, unsigned(ids.size())).first->second;
                } else {
                    t.id = --unique;
                }
                tokens.push_back(t);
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
        double value = -(body + (tokens[c.starts.front() + c.length - 1].call ? 0 : 1));
        unsigned end = 0;
        // Keep the full cost threshold for repeats that introduce a
        // new call/return pair. Credit fall-through only when all sites
        // can share the return or the last call.
        bool canFallThrough = std::all_of(c.starts.begin(), c.starts.end(), [&](unsigned s) {
            const Token &last = tokens[s + c.length - 1];
            return last.leaves >= 0 || last.call;
        });
        for (unsigned s : c.starts) {
            const Token &last = tokens[s + c.length - 1];
            // The first selected site at the physical end of a function
            // keeps the fragment in place (runInto below). Credit the
            // whole body there, even when that site runs frequently.
            bool fall = canFallThrough && last.atEnd;
            double cost = kDoubtBytes + kBytesPerRun * tokens[s].runs;
            if (last.leaves >= 0 || last.call) cost *= kJumpTime;
            double site = body + std::max(last.leaves, 0);
            if (!fall) site -= kCallBytes + (anyTime ? 0 : cost);
            if (s < end || site <= 0) continue;
            if (std::find(used.begin() + s, used.begin() + s + c.length, true) != used.begin() + s + c.length) continue;
            if (fall) canFallThrough = false;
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
            bool jumps = tokens[c.starts.front() + c.length - 1].call;
            if (jumps) B.insts.back().op = Op::LJMP;
            else B.insts.push_back(Inst(Op::RET));
            F.saved = -body - (jumps ? 0 : 1);
            F.MF.blocks.push_back(std::move(B));
            std::map<int, int> perFunction;
            int most = 0;
            for (unsigned s : c.starts) {
                sites.push_back({s, c.length, int(out.size())});
                F.saved += body + std::max(tokens[s + c.length - 1].leaves, 0) - kCallBytes;
                int n = ++perFunction[tokens[s].func];
                if (n > most) most = n, F.after = tokens[s].func;
                for (unsigned k = 0; k < c.length; ++k) used[s + k] = true, tokens[s + k].id = --unique;
            }
            F.sites = unsigned(c.starts.size());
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
        if (z.leaves >= 0) call.op = Op::LJMP;
        insts.erase(insts.begin() + a.inst + 1, insts.begin() + z.inst + 1 + std::max(z.leaves, 0));
        insts[size_t(a.inst)] = std::move(call);
    }

    if (C.cpu->xpage) sharePageCopies(C, funcs, out, movable, anyTime);
    // A function that ends in a jump to a fragment can run into it instead.
    std::map<int, Fragment *> bySym;
    for (Fragment &F : out) bySym[F.sym] = &F;
    for (size_t f = 0; f < funcs.size(); ++f) {
        if (!funcs[f]) continue;
        convertTailCalls(*funcs[f]); // where a ret stands behind a label
        if (funcs[f]->blocks.back().insts.empty()) continue;
        auto &insts = funcs[f]->blocks.back().insts;
        if (insts.back().op != Op::LJMP || insts.back().a.kind != Operand::Func) continue;
        auto it = bySym.find(insts.back().a.sym);
        if (it == bySym.end() || it->second->runInto) continue;
        it->second->runInto = true;
        it->second->after = int(f);
        it->second->saved += kCallBytes;
        insts.pop_back();
    }
    for (auto &entry : entries) out.push_back(std::move(entry));
    return out;
}

} // namespace mcc51

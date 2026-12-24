// Register allocation for mcc51 machine IR, and parallel-copy lowering.
//
// Every virtual register gets a register R0-R7 or an IRAM frame slot. Both
// are legal in the positions selection uses, so allocation is coloring with
// an unbounded supply of slot colors and no spill code. A vreg live across
// an instruction that writes a physical register cannot take that register;
// calls write all of R0-R7, so values live across calls land in slots. A
// physical register is itself live from its write to its last read, and
// nothing defined in between can take it, not even a value never read.
#include "CodeGen/RegAlloc.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/BitVector.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <map>

using namespace mcc51::mir;

namespace mcc51 {

namespace {

bool isBranch(Op op) {
    switch (op) {
    case Op::JZ: case Op::JNZ: case Op::JC: case Op::JNC: case Op::JB: case Op::JNB:
    case Op::CJNE: case Op::DJNZ: case Op::SJMP: case Op::LJMP:
        return true;
    default:
        return false;
    }
}

bool endsBlock(const Inst &I) {
    return I.op == Op::SJMP || I.op == Op::LJMP || I.op == Op::RET || I.op == Op::RETI || I.op == Op::JMP ||
           I.op == Op::JTAB;
}

const Operand *branchTarget(const Inst &I) {
    if (!isBranch(I.op)) return nullptr;
    if (I.c.kind == Operand::Label) return &I.c;
    if (I.b.kind == Operand::Label) return &I.b;
    if (I.a.kind == Operand::Label) return &I.a;
    return nullptr;
}

void forEachVReg(const Inst &I, bool wantDefs, const std::function<void(int)> &f) {
    if (I.op == Op::PCOPY) {
        for (const Operand &o : wantDefs ? I.dsts : I.srcs)
            if (o.isVReg()) f(o.value);
        return;
    }
    Roles r = roles(I);
    if (wantDefs) {
        if (r.aDef && I.a.isVReg()) f(I.a.value);
        if (r.bDef && I.b.isVReg()) f(I.b.value);
    } else {
        if (r.aUse && I.a.isVReg()) f(I.a.value);
        if (r.bUse && I.b.isVReg()) f(I.b.value);
        if (I.c.isVReg()) f(I.c.value);
    }
}

// Physical registers R0-R7 that I reads. Inline assembly gets no values in
// registers from the compiler, so its blanket use mask does not count.
PhysMask physUses(const Inst &I) {
    if (I.op == Op::ASM || I.op == Op::TEXT) return 0;
    PhysMask m = I.uses;
    auto add = [&](const Operand &o, bool use) {
        if (o.kind == Operand::Reg && use) m |= bit(Phys(o.value));
        if (o.kind == Operand::IndR0) m |= bit(R0);
        if (o.kind == Operand::IndR1) m |= bit(R1);
    };
    for (const Operand &o : I.srcs) add(o, true);
    Roles r = roles(I);
    add(I.a, r.aUse);
    add(I.b, r.bUse);
    add(I.c, true);
    return m & kAllR;
}

PhysMask physDefs(const Inst &I) {
    PhysMask m = I.defs;
    if (I.op == Op::PCOPY) {
        for (const Operand &o : I.dsts)
            if (o.kind == Operand::Reg) m |= bit(Phys(o.value));
        return m;
    }
    Roles r = roles(I);
    if (r.aDef && I.a.kind == Operand::Reg) m |= bit(Phys(I.a.value));
    if (r.bDef && I.b.kind == Operand::Reg) m |= bit(Phys(I.b.value));
    return m;
}

// MCC51_FAULT=regalloc makes the allocator ignore physical registers in use,
// to check that verifyAllocation notices.
bool faultRegalloc() {
    static const bool on = [] {
        const char *f = std::getenv("MCC51_FAULT");
        return f && std::string(f) == "regalloc";
    }();
    return on;
}

// Values are the virtual registers 0..nv-1, then R0-R7. Returns the values
// live out of each block.
std::vector<llvm::BitVector> liveOutValues(const mir::Function &MF) {
    unsigned nv = unsigned(MF.numVRegs), n = nv + 8;
    size_t nb = MF.blocks.size();
    std::vector<llvm::BitVector> use(nb, llvm::BitVector(n)), def(nb, llvm::BitVector(n));
    for (size_t b = 0; b < nb; ++b)
        for (const Inst &I : MF.blocks[b].insts) {
            auto read = [&](unsigned v) {
                if (!def[b][v]) use[b].set(v);
            };
            forEachVReg(I, false, [&](int v) { read(unsigned(v)); });
            PhysMask pu = physUses(I), pd = physDefs(I);
            for (unsigned p = 0; p < 8; ++p)
                if (pu & bit(Phys(p))) read(nv + p);
            forEachVReg(I, true, [&](int v) { def[b].set(unsigned(v)); });
            for (unsigned p = 0; p < 8; ++p)
                if (pd & bit(Phys(p))) def[b].set(nv + p);
        }
    std::vector<llvm::BitVector> liveIn(nb, llvm::BitVector(n)), liveOut(nb, llvm::BitVector(n));
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = nb; b-- > 0;) {
            llvm::BitVector out(n);
            for (int s : MF.blocks[b].succs) out |= liveIn[s];
            llvm::BitVector in = out;
            in.reset(def[b]);
            in |= use[b];
            if (in != liveIn[b] || out != liveOut[b]) {
                liveIn[b] = std::move(in);
                liveOut[b] = std::move(out);
                changed = true;
            }
        }
    }
    return liveOut;
}

} // namespace

Roles roles(const Inst &I) {
    Roles r;
    switch (I.op) {
    case Op::MOV: case Op::MOVX: case Op::MOVC: case Op::POP:
        r.aDef = true; r.bUse = true; break;
    case Op::ADD: case Op::ADDC: case Op::SUBB: case Op::ANL: case Op::ORL: case Op::XRL:
        r.aUse = r.aDef = true; r.bUse = true; break;
    case Op::INC: case Op::DEC: case Op::CPL: case Op::RL: case Op::RLC: case Op::RR: case Op::RRC:
    case Op::SWAP: case Op::DA: case Op::DJNZ:
        r.aUse = r.aDef = true; break;
    case Op::CLR: case Op::SETB:
        r.aDef = true; break;
    case Op::XCH:
        r.aUse = r.aDef = r.bUse = r.bDef = true; break;
    case Op::PUSH:
        r.aUse = true; break;
    case Op::CJNE:
        r.aUse = r.bUse = true; break;
    default: break;
    }
    return r;
}

void computeCFG(mir::Function &MF) {
    std::map<int, int> index;
    for (size_t i = 0; i < MF.blocks.size(); ++i) index[MF.blocks[i].label] = int(i);
    for (auto &B : MF.blocks) B.succs.clear(), B.preds.clear();
    for (size_t i = 0; i < MF.blocks.size(); ++i) {
        Block &B = MF.blocks[i];
        bool falls = true;
        for (const Inst &I : B.insts) {
            if (const Operand *t = branchTarget(I)) B.succs.push_back(index.at(t->value));
            if (I.op == Op::JTAB)
                for (const Operand &t : I.srcs) B.succs.push_back(index.at(t.value));
            if (endsBlock(I)) falls = false;
        }
        if (falls && i + 1 < MF.blocks.size()) B.succs.push_back(int(i + 1));
        std::sort(B.succs.begin(), B.succs.end());
        B.succs.erase(std::unique(B.succs.begin(), B.succs.end()), B.succs.end());
    }
    for (size_t i = 0; i < MF.blocks.size(); ++i)
        for (int s : MF.blocks[i].succs) MF.blocks[s].preds.push_back(int(i));

    // Loop depth from back edges found by DFS.
    size_t n = MF.blocks.size();
    std::vector<int> state(n, 0), stack;
    std::vector<std::pair<int, int>> back;
    std::vector<std::pair<int, size_t>> work{{0, 0}};
    if (n) state[0] = 1;
    while (!work.empty()) {
        auto &[b, k] = work.back();
        if (k < MF.blocks[b].succs.size()) {
            int s = MF.blocks[b].succs[k++];
            if (state[s] == 0) {
                state[s] = 1;
                work.push_back({s, 0});
            } else if (state[s] == 1) {
                back.push_back({b, s});
            }
        } else {
            state[b] = 2;
            work.pop_back();
        }
    }
    for (auto &B : MF.blocks) B.loopDepth = 0;
    for (auto [tail, head] : back) {
        std::vector<bool> in(n, false);
        std::vector<int> w{tail};
        in[head] = true;
        while (!w.empty()) {
            int b = w.back();
            w.pop_back();
            if (in[b]) continue;
            in[b] = true;
            for (int p : MF.blocks[b].preds) w.push_back(p);
        }
        for (size_t i = 0; i < n; ++i)
            if (in[i]) ++MF.blocks[i].loopDepth;
    }
}

PhysMask writtenRegisters(const Function &MF) {
    if (MF.naked) return kAllPhys;
    PhysMask m = kAllPhys & ~kAllR;
    auto add = [&](const Operand &o) {
        if (o.kind == Operand::Reg && o.value <= R7) m |= bit(Phys(o.value));
        if (o.isVReg() && MF.locs[o.value].kind == Loc::Reg) m |= bit(Phys(MF.locs[o.value].index));
    };
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts) {
            if (I.op == Op::ASM || I.op == Op::TEXT) return kAllPhys;
            m |= I.defs & kAllPhys;
            for (const Operand &o : I.dsts) add(o);
            Roles r = roles(I);
            if (r.aDef) add(I.a);
            if (r.bDef) add(I.b);
        }
    return m;
}

void allocateRegisters(mir::Function &MF, bool mergeCopies, bool abiFirst) {
    computeCFG(MF);
    int nv = MF.numVRegs;
    size_t nb = MF.blocks.size();
    MF.locs.assign(nv, Loc{});
    if (nv == 0) return;

    std::vector<llvm::BitVector> liveOut = liveOutValues(MF);

    // Interference, forbidden registers, weights and copy hints.
    std::vector<llvm::BitVector> adj(nv, llvm::BitVector(nv));
    std::vector<PhysMask> forbid(nv, 0);
    std::vector<double> weight(nv, 0);
    std::vector<std::vector<int>> hintV(nv);
    std::vector<PhysMask> hintP(nv, 0);
    std::vector<unsigned> occ(nv, 0);
    struct Copy {
        double weight;
        int dst, src;
    };
    std::vector<Copy> copies;
    for (size_t b = 0; b < nb; ++b) {
        double w = 1;
        for (unsigned d = 0; d < MF.blocks[b].loopDepth && d < 4; ++d) w *= 8;
        llvm::BitVector live = liveOut[b];
        auto &insts = MF.blocks[b].insts;
        for (size_t k = insts.size(); k-- > 0;) {
            const Inst &I = insts[k];
            PhysMask pd = physDefs(I), pu = physUses(I);
            std::vector<int> defs;
            forEachVReg(I, true, [&](int v) { defs.push_back(v); });
            // Defined vregs interfere with everything live after, and with
            // each other (parallel copies write all destinations at once).
            for (int d : defs) {
                ++occ[d];
                for (int l : live.set_bits()) {
                    if (l >= nv) {
                        if (!faultRegalloc()) forbid[d] |= bit(Phys(l - nv));
                    } else if (l != d) {
                        adj[d].set(l), adj[l].set(d);
                    }
                }
                forbid[d] |= pd;
                weight[d] += w;
            }
            for (size_t i = 0; i < defs.size(); ++i)
                for (size_t j = i + 1; j < defs.size(); ++j)
                    if (defs[i] != defs[j]) adj[defs[i]].set(defs[j]), adj[defs[j]].set(defs[i]);
            for (int l : live.set_bits())
                if (l < nv) forbid[l] |= pd;
            for (int d : defs) live.reset(d);
            for (unsigned p = 0; p < 8; ++p) {
                if (pd & bit(Phys(p))) live.reset(unsigned(nv) + p);
                if (pu & bit(Phys(p))) live.set(unsigned(nv) + p);
            }
            if (I.op == Op::PCOPY) {
                for (size_t i = 0; i < I.dsts.size(); ++i) {
                    const Operand &d = I.dsts[i], &s = I.srcs[i];
                    if (d.isVReg() && s.isVReg()) {
                        hintV[d.value].push_back(s.value), hintV[s.value].push_back(d.value);
                        copies.push_back({w, d.value, s.value});
                    }
                    if (d.isVReg() && s.kind == Operand::Reg && s.value <= R7) hintP[d.value] |= bit(Phys(s.value));
                    if (s.isVReg() && d.kind == Operand::Reg && d.value <= R7) hintP[s.value] |= bit(Phys(d.value));
                }
            }
            forEachVReg(I, false, [&](int v) {
                live.set(v);
                weight[v] += w;
                ++occ[v];
            });
        }
    }
    // Give the two ends of a copy one place if they are never live with
    // different values at once, the copies that run most first. Hints alone
    // often come too late: a loop counter and its next value each take the
    // register that is free when their turn comes. Merging whenever possible
    // measured better than only where the result surely gets a register: on
    // the RK87 images it saves about four times as many bytes.
    std::vector<int> merged(nv);
    for (int v = 0; v < nv; ++v) merged[v] = v;
    auto placeOf = [&](int v) {
        while (merged[v] != v) v = merged[v];
        return v;
    };
    if (mergeCopies) {
        std::stable_sort(copies.begin(), copies.end(), [](const Copy &x, const Copy &y) { return x.weight > y.weight; });
        for (const Copy &c : copies) {
            int a = placeOf(c.dst), b = placeOf(c.src);
            if (a == b || adj[a].test(b)) continue;
            merged[b] = a;
            for (int u : adj[b].set_bits()) adj[u].reset(b), adj[u].set(a), adj[a].set(u);
            adj[b].reset();
            forbid[a] |= forbid[b];
            hintP[a] |= hintP[b];
            weight[a] += weight[b];
            occ[a] += occ[b];
            hintV[a].insert(hintV[a].end(), hintV[b].begin(), hintV[b].end());
            hintV[b].clear();
        }
        for (int v = 0; v < nv; ++v) {
            for (int &h : hintV[v]) h = placeOf(h);
            hintV[v].erase(std::remove(hintV[v].begin(), hintV[v].end(), v), hintV[v].end());
        }
    }
    // Greedy coloring, heaviest first.
    std::vector<int> order(nv);
    for (int i = 0; i < nv; ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return weight[a] > weight[b]; });
    // A heavily used temporary can take a parameter's register before
    // we see the parameter. Try giving copies to/from ABI registers first
    // choice, keeping the weight order within each group.
    if (abiFirst)
        std::stable_partition(order.begin(), order.end(), [&](int v) { return hintP[v] != 0; });
    static const Phys prefer[] = {R7, R6, R5, R4, R3, R2, R1, R0};
    unsigned slots = 0;
    for (int v : order) {
        if (merged[v] != v) continue;
        PhysMask taken = forbid[v];
        std::vector<bool> slotTaken;
        for (int u : adj[v].set_bits()) {
            const Loc &l = MF.locs[u];
            if (l.kind == Loc::Reg) taken |= bit(Phys(l.index));
            if (l.kind == Loc::Slot) {
                if (slotTaken.size() <= l.index) slotTaken.resize(l.index + 1);
                slotTaken[l.index] = true;
            }
        }
        int choice = -1;
        // Hints: a copy partner's register, or a physical copy register.
        for (int h : hintV[v]) {
            const Loc &l = MF.locs[h];
            if (l.kind == Loc::Reg && !(taken & bit(Phys(l.index)))) {
                choice = l.index;
                break;
            }
        }
        if (choice < 0)
            for (Phys p : prefer)
                if ((hintP[v] & bit(p)) && !(taken & bit(p))) {
                    choice = p;
                    break;
                }
        if (choice < 0 && weight[v] > 0)
            for (Phys p : prefer)
                if (!(taken & bit(p))) {
                    choice = p;
                    break;
                }
        if (choice >= 0) {
            MF.locs[v] = Loc{Loc::Reg, uint8_t(choice)};
            continue;
        }
        unsigned s = 0;
        while (s < slotTaken.size() && slotTaken[s]) ++s;
        MF.locs[v] = Loc{Loc::Slot, uint8_t(s)};
        if (s >= 255) llvm::errs() << "mcc51: frame of " << MF.name << " exceeds 255 bytes\n";
        slots = std::max(slots, s + 1);
    }
    // A vreg in a register whose copy partner sits in a slot can take that
    // slot instead, if no neighbour holds it. Each copy removed saves two
    // bytes, and each other access through a direct address instead of Rn
    // costs about one. Moving when the copies are at least as many as the
    // other accesses measured best (62 B on Sink87G wireless).
    for (int v = 0; v < nv; ++v) {
        if (merged[v] != v || MF.locs[v].kind != Loc::Reg || hintV[v].empty()) continue;
        llvm::SmallDenseMap<int, unsigned> inSlots;
        for (int h : hintV[v])
            if (MF.locs[h].kind == Loc::Slot) ++inSlots[h];
        int best = -1;
        unsigned bestK = 0;
        for (auto [h, k] : inSlots) {
            unsigned s = MF.locs[h].index;
            bool free = true;
            for (int u : adj[v].set_bits())
                if (MF.locs[u].kind == Loc::Slot && MF.locs[u].index == s) free = false;
            if (free && k > bestK) best = h, bestK = k;
        }
        if (best < 0) continue;
        unsigned other = occ[v] > bestK ? occ[v] - bestK : 0;
        if (bestK < other) continue;
        MF.locs[v] = MF.locs[best];
    }
    for (int v = 0; v < nv; ++v) MF.locs[v] = MF.locs[placeOf(v)];
    MF.numSlots = slots;
}

std::string verifyAllocation(const mir::Function &MF) {
    unsigned nv = unsigned(MF.numVRegs);
    // R0-R7 are places 0-7, frame slot s is 8 + s.
    auto place = [&](unsigned v) -> unsigned {
        if (v >= nv) return v - nv;
        const Loc &l = MF.locs[v];
        return l.kind == Loc::Slot ? 8u + l.index : l.index;
    };
    std::vector<llvm::BitVector> liveOut = liveOutValues(MF);
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        llvm::BitVector live = liveOut[b];
        auto &insts = MF.blocks[b].insts;
        for (size_t k = insts.size(); k-- > 0;) {
            const Inst &I = insts[k];
            std::vector<unsigned> defs, uses;
            forEachVReg(I, true, [&](int v) { defs.push_back(unsigned(v)); });
            forEachVReg(I, false, [&](int v) { uses.push_back(unsigned(v)); });
            PhysMask pd = physDefs(I), pu = physUses(I);
            for (unsigned p = 0; p < 8; ++p) {
                if (pd & bit(Phys(p))) defs.push_back(nv + p);
                if (pu & bit(Phys(p))) uses.push_back(nv + p);
            }
            // Writing one value must leave every other live value alone.
            for (unsigned d : defs)
                for (unsigned l : live.set_bits())
                    if (l != d && place(l) == place(d)) {
                        unsigned at = place(d);
                        return "puts two live values in " +
                               (at < 8 ? "r" + std::to_string(at) : "frame byte " + std::to_string(at - 8));
                    }
            for (unsigned d : defs) live.reset(d);
            for (unsigned u : uses) live.set(u);
        }
    }
    return {};
}

namespace {

// A location for parallel-copy sequencing: physical register or slot.
struct PLoc {
    enum Kind { None, Phys, Slot } kind = None;
    int index = 0;
    bool operator==(const PLoc &o) const { return kind == o.kind && index == o.index; }
};

PLoc plocOf(const mir::Function &MF, const Operand &o) {
    if (o.isVReg()) {
        const Loc &l = MF.locs[o.value];
        if (l.kind == Loc::Reg) return {PLoc::Phys, l.index};
        return {PLoc::Slot, l.index};
    }
    if (o.kind == Operand::Reg) return {PLoc::Phys, o.value};
    return {};
}

} // namespace

void lowerParallelCopies(mir::Function &MF) {
    for (auto &B : MF.blocks) {
        std::vector<Inst> out;
        out.reserve(B.insts.size());
        for (Inst &I : B.insts) {
            if (I.op != Op::PCOPY) {
                out.push_back(std::move(I));
                continue;
            }
            struct Copy {
                Operand d, s;
                PLoc dl, sl;
            };
            std::vector<Copy> pending, last;
            for (size_t i = 0; i < I.dsts.size(); ++i) {
                Copy c{I.dsts[i], I.srcs[i], plocOf(MF, I.dsts[i]), plocOf(MF, I.srcs[i])};
                if (c.sl.kind != PLoc::None && c.sl == c.dl) continue;
                if (c.d.isReg(A)) last.push_back(c);
                else pending.push_back(c);
            }
            auto move = [&](const Operand &d, const Operand &s) {
                Inst m(Op::MOV, d, s);
                m.src = I.src;
                out.push_back(std::move(m));
            };
            while (!pending.empty()) {
                bool progress = false;
                for (size_t i = 0; i < pending.size(); ++i) {
                    bool blocked = false;
                    for (size_t j = 0; j < pending.size(); ++j)
                        if (j != i && pending[j].sl.kind != PLoc::None && pending[j].sl == pending[i].dl) blocked = true;
                    for (auto &c : last)
                        if (c.sl.kind != PLoc::None && c.sl == pending[i].dl) blocked = true;
                    if (blocked) continue;
                    move(pending[i].d, pending[i].s);
                    pending.erase(pending.begin() + i);
                    progress = true;
                    break;
                }
                if (progress) continue;
                // Only cycles remain: park one source in A.
                Copy &c = pending.front();
                move(Operand::reg(A), c.s);
                c.s = Operand::reg(A);
                c.sl = {PLoc::Phys, A};
            }
            for (auto &c : last) move(c.d, c.s);
        }
        B.insts = std::move(out);
    }
}

} // namespace mcc51

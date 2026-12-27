// Post-allocation clean-ups on mcc51 machine IR. See Peephole.h.
#include "CodeGen/Peephole.h"
#include "Target.h"
#include "CodeGen/RegAlloc.h"

#include <map>
#include <set>
#include <optional>
#include <llvm/ADT/BitVector.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Support/MathExtras.h>

#include <algorithm>
#include <vector>

namespace mcc51 {

using namespace mir;

namespace {

// A location whose value only this function's code changes: R0-R7, B,
// DPL, DPH or a frame slot, or a constant. Device registers, globals and
// anything reached indirectly are not tracked.
struct Key {
    enum Kind : uint8_t { None, Phys, Slot, Imm, ImmSym } kind = None;
    int32_t a = 0, b = 0, c = 0;
    bool operator==(const Key &o) const { return kind == o.kind && a == o.a && b == o.b && c == o.c; }
};

Key keyOf(const Function &MF, const Operand &o) {
    switch (o.kind) {
    case Operand::VReg: {
        const Loc &l = MF.locs.at(o.value);
        if (l.kind == Loc::Reg) return {Key::Phys, l.index};
        if (l.kind == Loc::Slot) return {Key::Slot, l.index};
        return {};
    }
    case Operand::Reg:
        if (o.value <= R7 || o.value == B || o.value == DPL || o.value == DPH) return {Key::Phys, o.value};
        return {};
    case Operand::Imm:
        if (o.part == 2) return {};
        return {Key::Imm, o.value};
    case Operand::ImmSym:
        if (o.part == 2) return {};
        return {Key::ImmSym, o.sym, o.offset, o.part};
    default:
        return {};
    }
}

bool writesFirstOperand(Op op) {
    switch (op) {
    case Op::MOV: case Op::MOVX: case Op::MOVC: case Op::ADD: case Op::ADDC: case Op::SUBB:
    case Op::ANL: case Op::ORL: case Op::XRL: case Op::INC: case Op::DEC: case Op::CLR:
    case Op::CPL: case Op::SETB: case Op::RL: case Op::RLC: case Op::RR: case Op::RRC:
    case Op::SWAP: case Op::XCH: case Op::DA: case Op::POP: case Op::DJNZ:
        return true;
    default:
        return false;
    }
}

struct AccState {
    std::vector<Key> same; // locations and constants equal to A

    bool holds(const Key &k) const { return std::find(same.begin(), same.end(), k) != same.end(); }
    void clear() { same.clear(); }
    void kill(const Key &k) { same.erase(std::remove(same.begin(), same.end(), k), same.end()); }
    void killKind(Key::Kind kind) {
        same.erase(std::remove_if(same.begin(), same.end(), [&](const Key &k) { return k.kind == kind; }),
                   same.end());
    }
    void killRegs(PhysMask m) {
        same.erase(std::remove_if(same.begin(), same.end(),
                                  [&](const Key &k) { return k.kind == Key::Phys && (m & bit(Phys(k.a))); }),
                   same.end());
    }
};

// Record what writing operand o does to the tracked locations.
void clobber(const Function &MF, AccState &s, const Operand &o) {
    switch (o.kind) {
    case Operand::Reg:
        if (o.value == A) s.clear();
        else s.kill(keyOf(MF, o));
        return;
    case Operand::VReg:
        s.kill(keyOf(MF, o));
        return;
    case Operand::Dir:
    case Operand::Sym:
    case Operand::Bit:
    case Operand::BitSym:
        // A direct byte or bit may be ACC, B or DPTR by address, a register
        // of some bank, or a frame slot.
        s.clear();
        return;
    case Operand::Dptr:
        s.killRegs(bit(DPL) | bit(DPH));
        return;
    case Operand::IndR0:
    case Operand::IndR1:
        s.killKind(Key::Phys);
        s.killKind(Key::Slot);
        return;
    default:
        return;
    }
}

} // namespace

namespace {

// Joins the states of A on every way into a return: in the block that ends
// in it, or on the edges into a block that holds nothing else.
struct ReturnStates {
    std::set<int> labels; // of blocks that only return
    PhysMask same = kAllR;
    bool any = false;
    void join(const AccState &s) {
        PhysMask m = 0;
        for (const Key &k : s.same)
            if (k.kind == Key::Phys && k.a <= R7) m |= bit(Phys(k.a));
        same &= m;
        any = true;
    }
};

unsigned trackAcc(Function &MF, AccMode mode, ReturnStates *returns);

} // namespace

unsigned removeRedundantAccMoves(Function &MF, AccMode mode) { return trackAcc(MF, mode, nullptr); }

PhysMask registersEqualToAcc(const Function &MF) {
    if (MF.naked || MF.interrupt || MF.critical) return 0;
    ReturnStates r;
    for (const Block &B : MF.blocks) {
        auto it = std::find_if(B.insts.begin(), B.insts.end(), [](const Inst &I) { return I.op != Op::LABEL; });
        if (it != B.insts.end() && it->op == Op::RET) r.labels.insert(B.label);
    }
    Function copy = MF;
    trackAcc(copy, AccMode::Remove, &r);
    return r.any ? r.same : 0;
}

namespace {

unsigned trackAcc(Function &MF, AccMode mode, ReturnStates *returns) {
    const bool remove = mode == AccMode::Remove, reuseRegisters = mode == AccMode::Reuse;
    unsigned removed = 0;
    for (Block &Bk : MF.blocks) {
        AccState s;
        std::vector<Inst> out;
        out.reserve(Bk.insts.size());
        const bool onlyReturns = returns && returns->labels.count(Bk.label);
        for (Inst &I : Bk.insts) {
            if (returns) {
                if (I.op == Op::RET && !onlyReturns) returns->join(s);
                for (const Operand *o : {&I.a, &I.b, &I.c})
                    if (I.op != Op::LABEL && o->kind == Operand::Label && returns->labels.count(o->value)) returns->join(s);
                for (const Operand &o : I.srcs)
                    if (o.kind == Operand::Label && returns->labels.count(o.value)) returns->join({});
            }
            switch (I.op) {
            case Op::LCALL:
                s.clear();
                for (unsigned r = 0; r <= R7; ++r)
                    if (I.same & bit(Phys(r))) s.same.push_back({Key::Phys, int(r)});
                out.push_back(std::move(I));
                continue;
            case Op::LABEL:
            case Op::ASM:
            case Op::TEXT:
            case Op::PCOPY:
                s.clear();
                out.push_back(std::move(I));
                continue;
            default:
                break;
            }
            if (I.op == Op::MOV && I.a.isReg(A)) {
                Key k = keyOf(MF, I.b);
                if (remove && k.kind != Key::None && s.holds(k) && !(I.defs & ~bit(A))) {
                    ++removed;
                    continue;
                }
                s.clear();
                if (k.kind != Key::None) s.same.push_back(k);
                out.push_back(std::move(I));
                continue;
            }
            if (I.op == Op::CLR && I.a.isReg(A)) {
                if (remove && s.holds({Key::Imm, 0})) {
                    ++removed;
                    continue;
                }
                s.clear();
                s.same.push_back({Key::Imm, 0});
                out.push_back(std::move(I));
                continue;
            }
            // After allocation, MOV Rn,direct (including another Rm)
            // and MOV Rn,#imm can both use the one-byte MOV Rn,A.
            // Direct destinations can use A too. Leave self copies
            // alone: the emitter drops them entirely.
            if (reuseRegisters && I.op == Op::MOV && !I.defs && !I.uses) {
                Key src = keyOf(MF, I.b), dst = keyOf(MF, I.a);
                if (src.kind != Key::None && s.holds(src) && !(src == dst) &&
                    (dst.kind == Key::Slot || dst.kind == Key::Phys)) {
                    I.b = Operand::reg(A);
                    ++removed;
                }
            }
            if (I.op == Op::MOV && I.b.isReg(A)) {
                Key k = keyOf(MF, I.a);
                if (remove && (k.kind == Key::Phys || k.kind == Key::Slot) && s.holds(k) && !I.defs) {
                    ++removed;
                    continue;
                }
                clobber(MF, s, I.a);
                if (k.kind == Key::Phys || k.kind == Key::Slot) s.same.push_back(k);
                if (I.defs) {
                    if (I.defs & bit(A)) s.clear();
                    s.killRegs(I.defs);
                }
                out.push_back(std::move(I));
                continue;
            }
            // Zero plus zero plus carry leaves A = CY and CY = 0.
            // Rotating the cleared accumulator does both in one byte.
            if (reuseRegisters && I.op == Op::ADDC && I.a.isReg(A) && I.b == Operand::imm(0) &&
                s.holds({Key::Imm, 0})) {
                I.op = Op::RLC;
                I.b = {};
                ++removed;
            }
            // add a,acc doubles A. A register R0-R7 known to equal A does the
            // same with the same flags in one byte instead of two. Run last,
            // after dead copies are gone (none is kept alive for this) and
            // after tail merging (a merged tail starts at a label, so tails
            // that this would make differ stay merged).
            if (reuseRegisters && (I.op == Op::ADD || I.op == Op::ADDC) && I.a.isReg(A) && I.b.isReg(A))
                for (const Key &k : s.same)
                    if (k.kind == Key::Phys && k.a <= R7) {
                        I.b = Operand::reg(Phys(k.a));
                        ++removed;
                        break;
                    }
            // Anything else: forget what it may change.
            if (writesFirstOperand(I.op)) clobber(MF, s, I.a);
            if (I.op == Op::XCH) clobber(MF, s, I.b);
            switch (I.op) {
            case Op::ADD: case Op::ADDC: case Op::SUBB: case Op::MOVC: case Op::RL: case Op::RLC:
            case Op::RR: case Op::RRC: case Op::SWAP: case Op::DA: case Op::MUL: case Op::DIV:
            case Op::XCH:
                s.clear();
                break;
            default:
                break;
            }
            if (I.op == Op::MUL || I.op == Op::DIV) s.killRegs(bit(B));
            if (I.defs & bit(A)) s.clear();
            s.killRegs(I.defs);
            out.push_back(std::move(I));
        }
        Bk.insts = std::move(out);
        // Falls into the next block.
        size_t next = size_t(&Bk - MF.blocks.data()) + 1;
        if (returns && next < MF.blocks.size() && returns->labels.count(MF.blocks[next].label)) {
            Op last = Bk.insts.empty() ? Op::LABEL : Bk.insts.back().op;
            if (last != Op::SJMP && last != Op::LJMP && last != Op::RET && last != Op::JTAB && last != Op::JMP) returns->join(s);
        }
    }
    return removed;
}


// Liveness index: R0-R7 are 0-7, frame slot s is 8 + s. -1: untracked.
int liveIndex(const Function &MF, const Operand &o) {
    if (o.kind == Operand::VReg) {
        const Loc &l = MF.locs.at(o.value);
        if (l.kind == Loc::Reg) return l.index <= R7 ? int(l.index) : -1;
        if (l.kind == Loc::Slot) return 8 + int(l.index);
        return -1;
    }
    if (o.kind == Operand::Reg && o.value <= R7) return o.value;
    return -1;
}

// MOV operand classes, for which source and destination pairs exist.
enum class MovClass { Acc, Rn, Direct, Indirect, Immediate, Other };

MovClass movClass(const Function &MF, const Operand &o) {
    switch (o.kind) {
    case Operand::VReg: {
        const Loc &l = MF.locs.at(o.value);
        if (l.kind == Loc::Reg) return MovClass::Rn;
        if (l.kind == Loc::Slot) return MovClass::Direct;
        return MovClass::Other;
    }
    case Operand::Reg:
        if (o.value == A) return MovClass::Acc;
        if (o.value <= R7) return MovClass::Rn;
        if (o.value == B || o.value == DPL || o.value == DPH) return MovClass::Direct;
        return MovClass::Other;
    case Operand::Dir: case Operand::Sym: return MovClass::Direct;
    case Operand::IndR0: case Operand::IndR1: return MovClass::Indirect;
    case Operand::Imm: case Operand::ImmSym: return o.part == 2 ? MovClass::Other : MovClass::Immediate;
    default: return MovClass::Other;
    }
}

bool movExists(MovClass d, MovClass s) {
    using M = MovClass;
    switch (d) {
    case M::Acc: return s == M::Rn || s == M::Direct || s == M::Indirect || s == M::Immediate;
    case M::Rn: return s == M::Acc || s == M::Direct || s == M::Immediate;
    case M::Direct: return s != M::Other;
    case M::Indirect: return s == M::Acc || s == M::Direct || s == M::Immediate;
    default: return false;
    }
}

bool readsPhys(const Inst &I, Phys p);
bool writesPhys(const Inst &I, Phys p);

// Only drop operations on compiler-owned values. In particular a load
// into an unused byte can still be a volatile or peripheral read.
bool scratchOnly(const Inst &I) {
    if (I.defs || I.uses || (!I.a.isReg(A) && !I.a.isReg(CY))) return false;
    switch (I.op) {
    case Op::MOV: case Op::ADD: case Op::ADDC: case Op::SUBB:
    case Op::ORL: case Op::ANL: case Op::XRL:
        return I.b.isVReg() || I.b.kind == Operand::Reg || I.b.isImm();
    case Op::CLR: case Op::CPL: case Op::SETB: case Op::INC: case Op::DEC:
    case Op::RL: case Op::RLC: case Op::RR: case Op::RRC: case Op::SWAP:
        return true;
    default:
        return false;
    }
}

struct UseDef {
    llvm::BitVector use, def;
    bool all = false; // reads everything (inline text)
};

// Two bits after the frame slots track the accumulator and carry.
unsigned livePlaces(const Function &MF) { return 8 + MF.numSlots + 2; }

UseDef useDef(const Function &MF, const Inst &I) {
    unsigned n = livePlaces(MF);
    UseDef u{llvm::BitVector(n), llvm::BitVector(n)};
    if (I.op == Op::TEXT || I.op == Op::ASM) u.all = true;
    for (unsigned r = 0; r <= R7; ++r) {
        if (I.uses & bit(Phys(r))) u.use.set(r);
        if (I.defs & bit(Phys(r))) u.def.set(r);
    }
    if (readsPhys(I, A)) u.use.set(n - 2);
    if (readsPhys(I, CY)) u.use.set(n - 1);
    if (writesPhys(I, A)) u.def.set(n - 2);
    if (writesPhys(I, CY)) u.def.set(n - 1);
    Roles ro = roles(I);
    auto mark = [&](const Operand &o, bool isUse, bool isDef) {
        if (o.kind == Operand::IndR0) u.use.set(R0);
        if (o.kind == Operand::IndR1) u.use.set(R1);
        int k = liveIndex(MF, o);
        if (k < 0) return;
        if (isUse) u.use.set(unsigned(k));
        if (isDef) u.def.set(unsigned(k));
    };
    mark(I.a, ro.aUse, ro.aDef);
    mark(I.b, ro.bUse, ro.bDef);
    mark(I.c, true, false);
    return u;
}

} // namespace

namespace {

bool isBranchOp(Op op) {
    switch (op) {
    case Op::JZ: case Op::JNZ: case Op::JC: case Op::JNC: case Op::JB: case Op::JNB: case Op::CJNE: case Op::DJNZ:
    case Op::SJMP: case Op::LJMP: case Op::JMP: case Op::JTAB:
        return true;
    default:
        return false;
    }
}

// Only carry setup and copies between known locations can separate the
// two moves. A direct address or symbol could name ACC or the temporary.
bool preservesAcc(const Function &MF, const Inst &I) {
    if (I.defs || I.uses) return false;
    if (I.op == Op::CLR || I.op == Op::SETB) return I.a.isReg(CY);
    return I.op == Op::MOV && (I.a.kind == Operand::Dptr || keyOf(MF, I.a).kind != Key::None) &&
           (I.b.isImm() || keyOf(MF, I.b).kind != Key::None);
}

// Whether I may read or write DPL or DPH. Calls, assembly and jumps count.
bool touchesDptr(const Inst &I) {
    if (I.op == Op::TEXT || I.op == Op::ASM || I.op == Op::LCALL || I.op == Op::LJMP || I.op == Op::SJMP ||
        I.op == Op::JMP || I.op == Op::JTAB || I.op == Op::MOVC || I.op == Op::RET || I.op == Op::RETI)
        return true;
    if ((I.uses | I.defs) & (bit(DPL) | bit(DPH))) return true;
    for (const Operand *o : {&I.a, &I.b, &I.c}) {
        if (o->isReg(DPL) || o->isReg(DPH)) return true;
        if (o->kind == Operand::IndDptr || o->kind == Operand::AtADptr || o->kind == Operand::Dptr) return true;
        // INSCON selects which pointer DPTR names (CpuProfile::dualDptr).
        if (o->kind == Operand::Dir && o->value == int(kSfrInscon)) return true;
    }
    return false;
}

} // namespace

unsigned combineDptrLoads(Function &MF) {
    auto half = [](const Inst &I, Phys p) {
        return I.op == Op::MOV && I.a.isReg(p) && (I.b.kind == Operand::Imm || I.b.kind == Operand::ImmSym) &&
               I.b.part < 2;
    };
    unsigned changed = 0;
    for (Block &B : MF.blocks)
        for (size_t i = 0; i + 1 < B.insts.size(); ++i) {
            const Inst &x = B.insts[i], &y = B.insts[i + 1];
            const Operand *lo, *hi;
            if (half(x, DPL) && half(y, DPH)) lo = &x.b, hi = &y.b;
            else if (half(x, DPH) && half(y, DPL)) lo = &y.b, hi = &x.b;
            else continue;
            Operand v;
            if (lo->kind == Operand::Imm && hi->kind == Operand::Imm)
                v = Operand::imm16((hi->value & 0xff) << 8 | (lo->value & 0xff));
            else if (lo->kind == Operand::ImmSym && hi->kind == Operand::ImmSym && lo->sym == hi->sym &&
                     lo->offset == hi->offset && lo->part == 0 && hi->part == 1)
                v = Operand::immSym(lo->sym, lo->offset, 2);
            else
                continue;
            Inst m(Op::MOV, Operand::of(Operand::Dptr), v);
            m.defs = bit(DPL) | bit(DPH);
            m.src = x.src;
            B.insts[i] = m;
            B.insts.erase(B.insts.begin() + long(i) + 1);
            ++changed;
        }
    return changed;
}

namespace {

// The same operand after allocation: virtual registers by location.
bool sameOperand(const Function &MF, const Operand &x, const Operand &y) {
    if (x.isVReg() && y.isVReg()) {
        const Loc &p = MF.locs.at(x.value), &q = MF.locs.at(y.value);
        return x.part == y.part && p.kind == q.kind && p.index == q.index;
    }
    return x.kind == y.kind && x.part == y.part && x.value == y.value && x.sym == y.sym && x.offset == y.offset;
}

bool sameInst(const Function &MF, const Inst &x, const Inst &y) {
    if (x.op != y.op || !sameOperand(MF, x.a, y.a) || !sameOperand(MF, x.b, y.b) || !sameOperand(MF, x.c, y.c) ||
        x.defs != y.defs || x.uses != y.uses || x.text != y.text || x.dsts.size() != y.dsts.size() ||
        x.srcs.size() != y.srcs.size())
        return false;
    for (size_t i = 0; i < x.dsts.size(); ++i)
        if (!sameOperand(MF, x.dsts[i], y.dsts[i])) return false;
    for (size_t i = 0; i < x.srcs.size(); ++i)
        if (!sameOperand(MF, x.srcs[i], y.srcs[i])) return false;
    return true;
}

// Instructions that may move to a shared tail: no labels, branches or
// inline assembly. Frame code (TEXT) is the same wherever it appears.
bool straight(const Inst &I) {
    switch (I.op) {
    case Op::LABEL: case Op::ASM: case Op::JZ: case Op::JNZ: case Op::JC: case Op::JNC: case Op::JB:
    case Op::JNB: case Op::CJNE: case Op::DJNZ: case Op::SJMP: case Op::LJMP: case Op::JMP: case Op::RET:
    case Op::RETI: case Op::JTAB: case Op::PCOPY:
        return false;
    default:
        return true;
    }
}

// Where a block goes when it is done: a key for its jump, tail call or
// return, or for the label of the block it falls into. term is 1 if the
// last instruction is that jump or return, 0 if the block falls through.
// Blocks ending in a conditional branch have no key.
struct Exit {
    std::string key;
    size_t term = 0;
};

Exit exitOf(const Function &MF, size_t b) {
    const Block &B = MF.blocks[b];
    if (B.insts.empty()) return {};
    const Inst &T = B.insts.back();
    switch (T.op) {
    case Op::RET: return {"ret", 1};
    case Op::RETI: return {"reti", 1};
    case Op::SJMP: case Op::LJMP:
        if (T.a.kind == Operand::Label) return {"L" + std::to_string(T.a.value), 1};
        if (T.a.kind == Operand::Func) return {"F" + std::to_string(T.a.sym) + "+" + std::to_string(T.a.offset), 1};
        return {};
    default:
        break;
    }
    if (!straight(T) || b + 1 == MF.blocks.size()) return {};
    const Block &N = MF.blocks[b + 1];
    if (N.insts.empty() || N.insts.front().op != Op::LABEL) return {};
    return {"L" + std::to_string(N.insts.front().a.value), 0};
}

} // namespace

unsigned hotLoopDepth(const Function &MF) { return MF.name == "_main" ? 2 : 1; }

unsigned mergeTails(Function &MF, const std::function<int(const Inst &)> &size) {
    if (MF.naked || MF.interrupt) return 0;
    const unsigned hot = hotLoopDepth(MF);
    int nextLabel = 0;
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts)
            if (I.op == Op::LABEL) nextLabel = std::max(nextLabel, I.a.value + 1);
    // A jump to a function usually relaxes to ajmp: count it as 2 bytes, so
    // that sharing only the jump never counts as a saving.
    auto bytes = [&](const Inst &I) {
        return (I.op == Op::LJMP || I.op == Op::SJMP) && I.a.kind == Operand::Func ? 2 : size(I);
    };
    unsigned merged = 0;
    for (bool again = true; again;) {
        again = false;
        computeCFG(MF);
        std::map<std::string, std::vector<std::pair<size_t, size_t>>> groups; // key -> (block, term)
        for (size_t b = 0; b < MF.blocks.size(); ++b)
            if (MF.blocks[b].loopDepth < hot)
                if (Exit e = exitOf(MF, b); !e.key.empty()) groups[e.key].push_back({b, e.term});
        // The pair with the largest saving. The block that keeps the tail
        // falls into it; the other drops the tail and its own terminator
        // for a short jump.
        int best = 0;
        size_t keep = 0, drop = 0, len = 0;
        for (auto &[key, bs] : groups)
            for (size_t i = 0; i < bs.size(); ++i)
                for (size_t j = 0; j < bs.size(); ++j) {
                    if (i == j) continue;
                    auto [kb, kt] = bs[i];
                    auto [db, dt] = bs[j];
                    if (kt == 0 && dt == 0 && i > j) continue; // symmetric
                    const auto &x = MF.blocks[kb].insts, &y = MF.blocks[db].insts;
                    size_t n = 0;
                    int shared = 0;
                    while (n + kt < x.size() && n + dt < y.size()) {
                        const Inst &p = x[x.size() - 1 - kt - n], &q = y[y.size() - 1 - dt - n];
                        if (!straight(p) || !sameInst(MF, p, q)) break;
                        shared += bytes(p);
                        ++n;
                    }
                    if (!n && !(kt && dt)) continue;
                    // Both end in the same jump or return: the drop side
                    // loses its copy of it too.
                    int saving = shared + (dt ? bytes(y.back()) : 0) - 2;
                    if (!n && kt && dt) saving = bytes(y.back()) - 2;
                    if (saving > best) best = saving, keep = kb, drop = db, len = n + kt;
                }
        if (best <= 0) break;
        // keep: [prefix][tail] becomes [prefix] then a new block [label][tail].
        size_t dropTerm = exitOf(MF, drop).term;
        size_t tail = len; // instructions moved out of keep, terminator included
        size_t shared = len - exitOf(MF, keep).term;
        Block &K = MF.blocks[keep];
        Block T;
        T.label = nextLabel++;
        T.runs = K.runs + MF.blocks[drop].runs;
        T.insts.push_back(Inst(Op::LABEL, Operand{Operand::Label, 0, T.label}));
        T.insts.insert(T.insts.end(), K.insts.end() - long(tail), K.insts.end());
        K.insts.erase(K.insts.end() - long(tail), K.insts.end());
        Block &D = MF.blocks[drop];
        D.insts.erase(D.insts.end() - long(shared + dropTerm), D.insts.end());
        D.insts.push_back(Inst(Op::SJMP, Operand{Operand::Label, 0, T.label}));
        MF.blocks.insert(MF.blocks.begin() + long(keep) + 1, std::move(T));
        ++merged;
        again = true;
    }
    return merged;
}

static std::vector<llvm::BitVector> liveInputs(const Function &MF) {
    unsigned n = livePlaces(MF);
    // Live-in per block, to a fixed point.
    std::vector<llvm::BitVector> liveIn(MF.blocks.size(), llvm::BitVector(n));
    for (bool again = true; again;) {
        again = false;
        for (size_t b = MF.blocks.size(); b-- > 0;) {
            llvm::BitVector live(n);
            for (int s : MF.blocks[b].succs) live |= liveIn[size_t(s)];
            const auto &insts = MF.blocks[b].insts;
            for (size_t i = insts.size(); i-- > 0;) {
                UseDef u = useDef(MF, insts[i]);
                if (u.all) live.set();
                live.reset(u.def);
                live |= u.use;
            }
            if (live != liveIn[b]) liveIn[b] = live, again = true;
        }
    }
    return liveIn;
}

std::vector<std::pair<Inst *, PhysMask>> resultsRead(Function &MF) {
    std::vector<std::pair<Inst *, PhysMask>> result;
    if (MF.naked) return result;
    computeCFG(MF);
    const unsigned n = livePlaces(MF);
    auto liveIn = liveInputs(MF);
    for (Block &B : MF.blocks) {
        llvm::BitVector live(n);
        for (int s : B.succs) live |= liveIn[size_t(s)];
        for (size_t i = B.insts.size(); i-- > 0;) {
            Inst &I = B.insts[i];
            if (I.op == Op::LCALL) {
                PhysMask m = live[n - 2] ? bit(A) : 0;
                for (unsigned r = 0; r <= R7; ++r)
                    if (live[r]) m |= bit(Phys(r));
                result.push_back({&I, m});
            }
            UseDef u = useDef(MF, I);
            if (u.all) live.set();
            live.reset(u.def);
            live |= u.use;
        }
    }
    return result;
}

PhysMask inputRegisters(Function &MF) {
    if (MF.naked || MF.blocks.empty()) return kAllPhys;
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts)
            if (I.op == Op::JMP || I.op == Op::PCOPY || I.op == Op::ASM) return kAllPhys;
    computeCFG(MF);
    auto live = liveInputs(MF);
    PhysMask mask = kAllPhys & ~kAllR;
    for (unsigned r = 0; r <= R7; ++r)
        if (live.front()[r]) mask |= bit(Phys(r));
    return mask;
}

unsigned foldDeadCopies(Function &MF) {
    if (MF.naked) return 0;
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts)
            if (I.op == Op::JMP || I.op == Op::PCOPY) return 0;
    const unsigned n = livePlaces(MF);
    unsigned changed = 0;
    for (int round = 0; round < 8; ++round) {
        computeCFG(MF);
        auto liveIn = liveInputs(MF);
        unsigned before = changed;
        for (size_t b = 0; b < MF.blocks.size(); ++b) {
            auto &insts = MF.blocks[b].insts;
            llvm::BitVector live(n);
            for (int s : MF.blocks[b].succs) live |= liveIn[size_t(s)];
            // Walk backwards; erase or fuse with live sets after each point.
            for (size_t i = insts.size(); i-- > 0;) {
                Inst &I = insts[i];
                // A cleared before RLC holds exactly 0 or 1.
                if (i >= 2 && I.op == Op::ANL && I.a.isReg(A) && I.b == Operand::imm(1) && scratchOnly(I) &&
                    insts[i - 1].op == Op::RLC && scratchOnly(insts[i - 1]) &&
                    insts[i - 2].op == Op::CLR && insts[i - 2].a.isReg(A) && scratchOnly(insts[i - 2])) {
                    insts.erase(insts.begin() + long(i));
                    ++changed;
                    continue;
                }
                // RRC transfers bit 0 to carry. If A dies, its other
                // bits need no masking. RLC followed by RRC restores
                // both A and carry. XOR 1 between them flips only CY.
                if (i && I.op == Op::RRC && scratchOnly(I) && scratchOnly(insts[i - 1])) {
                    const Inst &P = insts[i - 1];
                    if (P.op == Op::ANL && P.a.isReg(A) && P.b == Operand::imm(1) && !live[n - 2]) {
                        insts.erase(insts.begin() + long(i - 1));
                        ++changed;
                        continue;
                    }
                    bool invert = P.op == Op::XRL && P.b == Operand::imm(1) && i >= 2 &&
                                  insts[i - 2].op == Op::RLC && scratchOnly(insts[i - 2]);
                    if (invert) {
                        insts[i - 2].op = Op::CPL;
                        insts[i - 2].a = Operand::reg(CY);
                    }
                    if (invert || P.op == Op::RLC) {
                        insts.erase(insts.begin() + long(i - 1), insts.begin() + long(i + 1));
                        --i;
                        ++changed;
                        continue;
                    }
                }
                // mov x,a; mov a,y; op a,x -> mov x,a; op a,y.
                // Leave the save for liveness to drop if x is dead.
                if (i >= 2 && I.a.isReg(A) && !I.defs && !I.uses &&
                    (I.op == Op::ADD || I.op == Op::ADDC || I.op == Op::ANL || I.op == Op::ORL || I.op == Op::XRL)) {
                    const Inst &S = insts[i - 2], &L = insts[i - 1];
                    int x = liveIndex(MF, I.b);
                    if (x >= 0 && S.op == Op::MOV && S.b.isReg(A) && liveIndex(MF, S.a) == x &&
                        !S.defs && !S.uses && L.op == Op::MOV && L.a.isReg(A) && !L.uses && !L.defs) {
                        // Only accept a symbol for an XRAM load promoted
                        // to direct RAM. Other symbols can denote SFRs.
                        auto *load = llvm::dyn_cast_or_null<llvm::LoadInst>(L.src);
                        if (liveIndex(MF, L.b) >= 0 || L.b.isImm() ||
                            (L.b.kind == Operand::Sym && load && load->getPointerAddressSpace() == AS_XDATA)) {
                            I.b = L.b;
                            insts.erase(insts.begin() + long(i - 1));
                            ++changed;
                            continue;
                        }
                    }
                }
                // mov x,a; [inc z]; mov a,y; cjne a,x,L
                // Equality is symmetric, but carry is not.
                if (I.op == Op::CJNE && I.a.isReg(A) && !I.defs && !I.uses && i >= 2 &&
                    !live[n - 2] && !live[n - 1]) {
                    int x = liveIndex(MF, I.b);
                    const Inst &L = insts[i - 1];
                    size_t j = i - 2;
                    if (j && (insts[j].op == Op::INC || insts[j].op == Op::DEC) &&
                        liveIndex(MF, insts[j].a) >= 0 && liveIndex(MF, insts[j].a) != x) --j;
                    const Inst &S = insts[j];
                    if (x >= 0 && !live[x] && L.op == Op::MOV && L.a.isReg(A) && liveIndex(MF, L.b) >= 0 &&
                        !L.uses && !L.defs && S.op == Op::MOV && S.b.isReg(A) && liveIndex(MF, S.a) == x) {
                        I.b = L.b;
                        insts.erase(insts.begin() + long(i - 1));
                        ++changed;
                        continue;
                    }
                }
                if (scratchOnly(I) && (!live[n - 2] || !writesPhys(I, A)) &&
                    (!live[n - 1] || !writesPhys(I, CY))) {
                    insts.erase(insts.begin() + long(i));
                    ++changed;
                    continue;
                }
                int k = I.op == Op::MOV && !I.defs ? liveIndex(MF, I.a) : -1;
                if (k >= 0 && !live.test(unsigned(k))) {
                    MovClass s = movClass(MF, I.b);
                    // A move nobody reads; memory reads may have effects.
                    if (s == MovClass::Acc || s == MovClass::Rn || s == MovClass::Immediate ||
                        (I.b.kind == Operand::VReg && s == MovClass::Direct) ||
                        (I.b.kind == Operand::Reg && s == MovClass::Direct)) {
                        insts.erase(insts.begin() + long(i));
                        ++changed;
                        continue;
                    }
                }
                // mov R,src ; mov dst,R  (R dead after the second)
                if (I.op == Op::MOV && !I.defs && i > 0) {
                    Inst &P = insts[i - 1];
                    int r = P.op == Op::MOV && !P.defs ? liveIndex(MF, P.a) : -1;
                    if (r >= 0 && liveIndex(MF, I.b) == r && liveIndex(MF, I.a) != r && !live.test(unsigned(r))) {
                        MovClass d = movClass(MF, I.a), s = movClass(MF, P.b);
                        bool same = I.a == P.b || (liveIndex(MF, I.a) >= 0 && liveIndex(MF, I.a) == liveIndex(MF, P.b));
                        if (same || movExists(d, s)) {
                            PhysMask uses = I.uses | P.uses;
                            Operand dst = I.a, src = P.b;
                            insts.erase(insts.begin() + long(i));
                            if (same && !(src.kind == Operand::Dir || src.kind == Operand::Sym)) {
                                insts.erase(insts.begin() + long(i - 1));
                                --i;
                                ++changed;
                                continue;
                            } else {
                                insts[i - 1].a = dst;
                                insts[i - 1].b = src;
                                insts[i - 1].uses = uses;
                            }
                            ++changed;
                            // Recompute from the fused instruction.
                            --i;
                            UseDef u = useDef(MF, insts[i]);
                            if (u.all) live.set();
                            live.reset(u.def);
                            live |= u.use;
                            continue;
                        }
                    }
                }
                // mov R,src ; ... ; mov dst,R -> mov dst,src ; ...
                // R dies here. Keep the read at its original position,
                // crossing nothing that touches R or the destination.
                bool toAcc = I.a.isReg(A) && !I.uses;
                if (I.op == Op::MOV && !I.defs && (I.a.isReg(DPL) || I.a.isReg(DPH) || toAcc)) {
                    int r = liveIndex(MF, I.b);
                    if (r >= 0 && !live.test(unsigned(r))) {
                        size_t j = i;
                        bool ok = false;
                        while (j-- > 0 && i - j <= 8) {
                            const Inst &K = insts[j];
                            if (K.op == Op::MOV && !K.defs && liveIndex(MF, K.a) == r) {
                                ok = movExists(movClass(MF, I.a), movClass(MF, K.b));
                                break;
                            }
                            if (toAcc ? !preservesAcc(MF, K) : K.op == Op::LABEL || isBranchOp(K.op) || touchesDptr(K))
                                break;
                            UseDef ku = useDef(MF, K);
                            if (ku.all || ku.use.test(unsigned(r)) || ku.def.test(unsigned(r))) break;
                        }
                        if (ok) {
                            insts[j].a = I.a;
                            insts[j].uses |= I.uses;
                            insts.erase(insts.begin() + long(i));
                            ++changed;
                            continue;
                        }
                    }
                }
                UseDef u = useDef(MF, I);
                if (u.all) live.set();
                live.reset(u.def);
                live |= u.use;
            }
        }
        if (changed == before) break;
    }
    return changed;
}

namespace {

bool readsPhys(const Inst &I, Phys p) {
    if (I.op == Op::TEXT || I.op == Op::ASM) return true;
    if (I.uses & bit(p)) return true;
    Roles ro = roles(I);
    if ((ro.aUse && I.a.isReg(p)) || (ro.bUse && I.b.isReg(p)) || I.c.isReg(p)) return true;
    if (p == A) {
        switch (I.op) {
        case Op::JZ: case Op::JNZ: case Op::MUL: case Op::DIV: case Op::JMP: return true;
        case Op::MOVC: return true; // @a+dptr or @a+pc
        default: break;
        }
        // A bit of A, by its address: mov c,acc.7 and jb acc.n.
        for (const Operand *o : {&I.a, &I.b})
            if (o->kind == Operand::Bit && (o->value & 0xf8) == 0xe0) return true;
        // MOV/MOVX sources such as @dptr do not read A; a write from A does.
        if (I.b.isReg(A) && !ro.bDef) return true;
    }
    if (p == CY) {
        switch (I.op) {
        case Op::ADDC: case Op::SUBB: case Op::RLC: case Op::RRC: case Op::JC: case Op::JNC: case Op::DA: return true;
        default: break;
        }
        if (I.b.isReg(CY)) return true;
    }
    return false;
}

bool writesPhys(const Inst &I, Phys p) {
    if (I.defs & bit(p)) return true;
    Roles ro = roles(I);
    if ((ro.aDef && I.a.isReg(p)) || (ro.bDef && I.b.isReg(p))) return true;
    if (p == A && (I.op == Op::MUL || I.op == Op::DIV)) return true;
    if (p == CY) {
        switch (I.op) {
        case Op::ADD: case Op::ADDC: case Op::SUBB: case Op::CJNE: case Op::RLC: case Op::RRC:
        case Op::MUL: case Op::DIV: case Op::DA:
            return true;
        default: break;
        }
    }
    return false;
}

// Whether p is dead after instruction i of block b. A block that does not
// end in a jump falls into the next one, which may still read A (switch
// chains do). Branch targets start fresh: A and C carry no value to them.
// The labels compareWithCjne adds are an exception, but the code at each
// is also reached by falling in, which this follows.
bool deadAfter(const Function &MF, size_t b, size_t i, Phys p) {
    for (size_t k = i + 1, hops = 0; hops < 8; ++hops, k = 0) {
        const auto &insts = MF.blocks[b].insts;
        for (; k < insts.size(); ++k) {
            const Inst &I = insts[k];
            if (readsPhys(I, p)) return false;
            if (writesPhys(I, p)) return true;
            if (I.op == Op::SJMP || I.op == Op::LJMP || I.op == Op::RET || I.op == Op::RETI) return true;
        }
        if (++b == MF.blocks.size()) return true;
    }
    return false;
}

} // namespace

void shortenImmediates(Function &MF) {
    if (MF.naked) return;
    computeCFG(MF);
    const unsigned n = livePlaces(MF);
    auto liveIn = liveInputs(MF);
    for (auto &B : MF.blocks) {
        llvm::BitVector live(n);
        for (int s : B.succs) live |= liveIn[size_t(s)];
        auto &v = B.insts;
        for (size_t i = v.size(); i-- > 0;) {
            Inst &I = v[i];
            if (I.op == Op::ADD && I.a.isReg(A) && I.b.kind == Operand::Imm && !I.defs &&
                (I.b.value == 1 || I.b.value == 255) && !live[n - 1]) {
                I.op = I.b.value == 1 ? Op::INC : Op::DEC;
                I.b = {};
            }
            // Each register or slot written from A saves one byte over an
            // immediate. Loading A costs one for zero, two otherwise.
            // Cross only other copies between compiler-owned locations.
            if (I.op == Op::MOV && I.b.kind == Operand::Imm && !I.defs && !I.uses &&
                liveIndex(MF, I.a) >= 0 && !live[n - 2]) {
                size_t start = i;
                int count = 1;
                for (size_t k = i; k-- > 0;) {
                    auto &M = v[k];
                    if (M.op != Op::MOV || M.defs || M.uses || liveIndex(MF, M.a) < 0 ||
                        (!M.b.isImm() && liveIndex(MF, M.b) < 0)) break;
                    if (M.b == I.b) start = k, ++count;
                }
                if (count > (I.b.value ? 2 : 1)) {
                    Operand imm = I.b;
                    Inst load(Op::MOV, Operand::reg(A), imm);
                    load.src = v[start].src;
                    for (size_t k = start; k <= i; ++k)
                        if (v[k].b == imm) v[k].b = Operand::reg(A);
                    v.insert(v.begin() + long(start), load);
                    ++i;
                }
            }
            UseDef u = useDef(MF, v[i]);
            if (u.all) live.set();
            live.reset(u.def);
            live |= u.use;
        }
    }
}

unsigned addCarryFirst(Function &MF) {
    if (MF.naked) return 0;
    unsigned changed = 0;
    for (Block &B : MF.blocks)
        for (size_t i = 0; i + 1 < B.insts.size(); ++i) {
            Inst &L = B.insts[i], &Ad = B.insts[i + 1];
            if (L.op != Op::MOV || !L.a.isReg(A) || L.b.isImm() || L.defs || L.uses || Ad.op != Op::ADDC ||
                !Ad.a.isReg(A) || Ad.b != Operand::imm(0) || Ad.defs || Ad.uses)
                continue;
            Ad.b = L.b;
            L.op = Op::CLR;
            L.b = {};
            ++changed;
        }
    return changed;
}

unsigned copyThroughAcc(Function &MF) {
    if (MF.naked) return 0;
    // Only what this code owns: reading a volatile byte twice is not the
    // same as reading it once.
    auto owned = [](const Operand &o) { return o.isVReg() || (o.kind == Operand::Reg && o.value <= R7); };
    // Bytes of a mov between A and X.
    auto acc = [&](const Operand &o) { return movClass(MF, o) == MovClass::Rn ? 1 : 2; };
    unsigned changed = 0;
    for (Block &B : MF.blocks)
        for (size_t i = 0; i + 1 < B.insts.size(); ++i) {
            Inst &C = B.insts[i], &L = B.insts[i + 1];
            if (C.op != Op::MOV || L.op != Op::MOV || !L.a.isReg(A) || C.defs || C.uses || L.defs || L.uses ||
                !owned(C.a) || !owned(C.b) || (L.b != C.a && L.b != C.b))
                continue;
            int copy = movClass(MF, C.a) == MovClass::Direct && movClass(MF, C.b) == MovClass::Direct ? 3 : 2;
            if (acc(C.a) + acc(C.b) >= copy + acc(L.b)) continue;
            L.a = C.a;
            L.b = C.a = Operand::reg(A);
            ++changed;
        }
    return changed;
}

unsigned useIncDec(Function &MF) {
    if (MF.naked) return 0;
    unsigned changed = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        auto &insts = MF.blocks[b].insts;
        for (size_t i = 0; i + 2 < insts.size(); ++i) {
            Inst &L = insts[i], &Ad = insts[i + 1], &S = insts[i + 2];
            if (L.op != Op::MOV || !L.a.isReg(A) || L.defs || Ad.op != Op::ADD || !Ad.a.isReg(A) || Ad.defs ||
                Ad.b.kind != Operand::Imm || (Ad.b.value != 1 && Ad.b.value != 0xff) || S.op != Op::MOV ||
                !S.b.isReg(A) || S.defs)
                continue;
            const Operand &x = L.b;
            bool same = x == S.a || (liveIndex(MF, x) >= 0 && liveIndex(MF, x) == liveIndex(MF, S.a));
            MovClass c = movClass(MF, x);
            if (!same || (c != MovClass::Rn && c != MovClass::Direct) || (x.kind == Operand::Reg && x.value > R7))
                continue;
            if (!deadAfter(MF, b, i + 2, CY)) continue;
            // A reload is only for what this code owns: a global may be volatile.
            bool reload = !deadAfter(MF, b, i + 2, A);
            if (reload && x.kind != Operand::VReg && x.kind != Operand::Reg) continue;
            Inst N(Ad.b.value == 1 ? Op::INC : Op::DEC, S.a);
            N.src = S.src;
            N.uses = L.uses | S.uses;
            if (reload) insts[i + 1] = L;
            insts[i] = N;
            insts.erase(insts.begin() + long(i) + (reload ? 2 : 1), insts.begin() + long(i) + 3);
            ++changed;
        }
    }
    return changed;
}

unsigned useBitJumps(Function &MF) {
    if (MF.naked) return 0;
    unsigned changed = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        auto &insts = MF.blocks[b].insts;
        // Replace count instructions from i, the last a jz or jnz.
        auto replace = [&](size_t i, size_t count, const Operand &tested) {
            const Inst &J = insts[i + count - 1];
            Inst N(J.op == Op::JZ ? Op::JNB : Op::JB, tested, J.a);
            N.src = J.src;
            for (size_t k = i; k < i + count; ++k) N.uses |= insts[k].uses;
            insts[i] = N;
            insts.erase(insts.begin() + long(i) + 1, insts.begin() + long(i + count));
            ++changed;
        };
        auto tests = [&](size_t i) { return i < insts.size() && (insts[i].op == Op::JZ || insts[i].op == Op::JNZ); };
        for (size_t i = 0; i + 1 < insts.size(); ++i) {
            const Inst &I = insts[i];
            if (I.defs) continue;
            if (I.op == Op::ANL && I.a.isReg(A) && I.b.kind == Operand::Imm && I.b.part != 2 && tests(i + 1) &&
                llvm::isPowerOf2_32(unsigned(I.b.value & 0xff)) && deadAfter(MF, b, i + 1, A)) {
                replace(i, 2, Operand::bitAddr(0xe0 + int(llvm::Log2_32(unsigned(I.b.value & 0xff)))));
            } else if (I.op == Op::MOV && I.a.isReg(CY) && (I.b.kind == Operand::Bit || I.b.kind == Operand::BitSym) &&
                       tests(i + 3) && insts[i + 1].op == Op::CLR && insts[i + 1].a.isReg(A) &&
                       insts[i + 2].op == Op::RLC && deadAfter(MF, b, i + 3, A) && deadAfter(MF, b, i + 3, CY)) {
                replace(i, 4, Operand(I.b));
            }
        }
    }
    return changed;
}

unsigned compareInPlace(Function &MF) {
    if (MF.naked) return 0;
    unsigned changed = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        auto &insts = MF.blocks[b].insts;
        for (size_t i = 0; i + 1 < insts.size(); ++i) {
            Inst &L = insts[i], &C = insts[i + 1];
            if (L.op != Op::MOV || !L.a.isReg(A) || L.defs || C.op != Op::CJNE || !C.a.isReg(A) || C.defs ||
                C.b.kind != Operand::Imm)
                continue;
            MovClass x = movClass(MF, L.b);
            if (x != MovClass::Rn && x != MovClass::Indirect) continue;
            if (!deadAfter(MF, b, i + 1, A)) continue;
            C.a = L.b;
            C.uses |= L.uses;
            insts.erase(insts.begin() + long(i));
            ++changed;
        }
    }
    return changed;
}

// Replace instructions [i, i + len) of block b with head, which ends in a
// conditional branch to a new label; skipped runs only when the branch is
// not taken, and the label leads to taken, then the rest of the block. As
// the selector does, a conditional branch ends its block.
void splitAtBranch(Function &MF, int &nextLabel, size_t b, size_t i, size_t len, std::vector<Inst> head,
                   std::vector<Inst> skipped, std::vector<Inst> taken, const Operand &label) {
    auto &insts = MF.blocks[b].insts;
    const llvm::Instruction *src = insts[i].src;
    Block T;
    T.label = label.value;
    T.insts.push_back(Inst(Op::LABEL, label));
    for (Inst &I : taken) I.src = src, T.insts.push_back(std::move(I));
    T.insts.insert(T.insts.end(), insts.begin() + long(i + len), insts.end());
    insts.erase(insts.begin() + long(i), insts.end());
    for (Inst &I : head) I.src = src, insts.push_back(std::move(I));
    size_t at = b + 1;
    if (!skipped.empty()) {
        Block S;
        S.label = nextLabel++;
        S.insts.push_back(Inst(Op::LABEL, Operand{Operand::Label, 0, S.label}));
        for (Inst &I : skipped) I.src = src, S.insts.push_back(std::move(I));
        MF.blocks.insert(MF.blocks.begin() + long(at++), std::move(S));
    }
    MF.blocks.insert(MF.blocks.begin() + long(at), std::move(T));
}

unsigned compareWithCjne(Function &MF) {
    if (MF.naked) return 0;
    int nextLabel = 0;
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts)
            if (I.op == Op::LABEL) nextLabel = std::max(nextLabel, I.a.value + 1);
    auto is = [](const Inst &I, Op op, const Operand &a) { return I.op == op && I.a == a && !I.defs; };
    auto isA = [&](const Inst &I, Op op) { return is(I, op, Operand::reg(A)); };
    auto isImm = [](const Operand &o, int v) { return o.kind == Operand::Imm && o.value == v; };
    unsigned changed = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        auto &insts = MF.blocks[b].insts;
        for (size_t i = 0; i < insts.size(); ++i) {
            auto at = [&](size_t k) -> const Inst * { return i + k < insts.size() ? &insts[i + k] : nullptr; };
            auto atIs = [&](size_t k, Op op) { const Inst *I = at(k); return I && isA(*I, op); };
            // The byte compared: R0-R7 or @Ri, never A.
            auto inPlace = [&](const Operand &x) {
                MovClass c = movClass(MF, x);
                return (c == MovClass::Rn && !(x.kind == Operand::Reg && x.value > R7)) || c == MovClass::Indirect;
            };
            enum { Eq, Ne, Lt, Ge } kind;
            size_t len;
            Operand x, k;
            if (atIs(0, Op::MOV) && inPlace(insts[i].b)) {
                // mov a,x; [xrl a,#K;] add a,#0xff; [cpl c;] clr a; rlc a
                x = insts[i].b;
                size_t j = 1;
                k = Operand::imm(0);
                if (atIs(j, Op::XRL) && at(j)->b.kind == Operand::Imm) k = at(j++)->b;
                if (!atIs(j, Op::ADD) || !isImm(at(j)->b, 0xff)) continue;
                ++j;
                bool eq = at(j) && is(*at(j), Op::CPL, Operand::reg(CY));
                if (eq) ++j;
                if (!atIs(j, Op::CLR) || !atIs(j + 1, Op::RLC)) continue;
                // x != 0 is already as short as the cjne form.
                if (!eq && k.value == 0) continue;
                kind = eq ? Eq : Ne;
                len = j + 2;
                // The arithmetic form leaves C clear, the cjne form does not.
                if (!deadAfter(MF, b, i + len - 1, CY)) continue;
            } else if (at(0) && is(insts[i], Op::CLR, Operand::reg(CY)) && atIs(1, Op::MOV) && inPlace(at(1)->b) &&
                       atIs(2, Op::SUBB) && at(2)->b.kind == Operand::Imm) {
                // clr c; mov a,x; subb a,#K; [cpl c;] clr a; rlc a. rlc
                // leaves C clear after both forms.
                x = at(1)->b;
                k = at(2)->b;
                size_t j = 3;
                bool ge = at(j) && is(*at(j), Op::CPL, Operand::reg(CY));
                if (ge) ++j;
                if (!atIs(j, Op::CLR) || !atIs(j + 1, Op::RLC)) continue;
                kind = ge ? Ge : Lt;
                len = j + 2;
            } else {
                continue;
            }
            Operand label{Operand::Label, 0, nextLabel++};
            std::vector<Inst> skipped, taken;
            switch (kind) {
            case Eq: skipped.push_back(Inst(Op::INC, Operand::reg(A))); break;
            case Ne:
                skipped.push_back(Inst(Op::DEC, Operand::reg(A)));
                taken.push_back(Inst(Op::INC, Operand::reg(A)));
                break;
            case Ge: taken.push_back(Inst(Op::CPL, Operand::reg(CY))); [[fallthrough]];
            case Lt: taken.push_back(Inst(Op::RLC, Operand::reg(A))); break;
            }
            splitAtBranch(MF, nextLabel, b, i, len, {Inst(Op::CLR, Operand::reg(A)), Inst(Op::CJNE, x, k, label)},
                          std::move(skipped), std::move(taken), label);
            ++changed;
            break; // continue in the new blocks
        }
    }
    return changed;
}

unsigned incDec16(Function &MF) {
    if (MF.naked) return 0;
    int nextLabel = 0;
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts)
            if (I.op == Op::LABEL) nextLabel = std::max(nextLabel, I.a.value + 1);
    auto isA = [](const Inst &I, Op op) { return I.op == op && I.a.isReg(A) && !I.defs; };
    auto isImm = [](const Operand &o, int v) { return o.kind == Operand::Imm && o.value == v; };
    // Compiler-owned: a virtual register or R0-R7, never C-visible memory.
    auto owned = [](const Operand &o) { return o.kind == Operand::VReg || (o.kind == Operand::Reg && o.value <= R7); };
    auto same = [&](const Operand &x, const Operand &y) {
        return x == y || (liveIndex(MF, x) >= 0 && liveIndex(MF, x) == liveIndex(MF, y));
    };
    unsigned changed = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        auto &insts = MF.blocks[b].insts;
        for (size_t i = 0; i + 5 < insts.size(); ++i) {
            const Inst &L0 = insts[i], &Ad = insts[i + 1], &S0 = insts[i + 2], &L1 = insts[i + 3],
                       &Ac = insts[i + 4], &S1 = insts[i + 5];
            if (!isA(L0, Op::MOV) || !isA(Ad, Op::ADD) || !isA(L1, Op::MOV) || !isA(Ac, Op::ADDC) ||
                S0.op != Op::MOV || !S0.b.isReg(A) || S0.defs || S1.op != Op::MOV || !S1.b.isReg(A) || S1.defs)
                continue;
            bool inc = isImm(Ad.b, 1) && isImm(Ac.b, 0), dec = isImm(Ad.b, 0xff) && isImm(Ac.b, 0xff);
            const Operand x0 = L0.b, x1 = L1.b;
            if ((!inc && !dec) || !owned(x0) || !owned(x1) || same(x0, x1)) continue;
            if (!deadAfter(MF, b, i + 5, A) || !deadAfter(MF, b, i + 5, CY)) continue;
            const llvm::Instruction *src = L0.src;
            auto at = [&](Inst I) { I.src = src; return I; };
            if (inc && S0.a.isReg(DPL) && S1.a.isReg(DPH)) {
                std::vector<Inst> rep{at(Inst(Op::MOV, Operand::reg(DPL), x0)), at(Inst(Op::MOV, Operand::reg(DPH), x1)),
                                      at(Inst(Op::INC, Operand::of(Operand::Dptr)))};
                insts.erase(insts.begin() + long(i), insts.begin() + long(i + 6));
                insts.insert(insts.begin() + long(i), rep.begin(), rep.end());
                ++changed;
                continue;
            }
            if (!same(x0, S0.a) || !same(x1, S1.a)) continue;
            MovClass c = movClass(MF, x0);
            if (c != MovClass::Rn && c != MovClass::Direct) continue;
            Op step = inc ? Op::INC : Op::DEC;
            Operand label{Operand::Label, 0, nextLabel++};
            std::vector<Inst> head{Inst(step, x0)};
            if (c == MovClass::Rn) {
                head.push_back(Inst(Op::CJNE, x0, Operand::imm(inc ? 0 : 0xff), label));
            } else {
                head.push_back(Inst(Op::MOV, Operand::reg(A), x0));
                if (inc) head.push_back(Inst(Op::JNZ, label));
                else head.push_back(Inst(Op::CJNE, Operand::reg(A), Operand::imm(0xff), label));
            }
            splitAtBranch(MF, nextLabel, b, i, 6, std::move(head), {Inst(step, x1)}, {}, label);
            ++changed;
            break; // continue in the new blocks
        }
    }
    return changed;
}

unsigned trackDptr(Function &MF) {
    if (MF.naked) return 0;
    auto isConst = [](const Operand &o) { return (o.kind == Operand::ImmSym || o.kind == Operand::Imm) && o.part == 2; };
    auto next = [](Operand o) {
        if (o.kind == Operand::ImmSym) ++o.offset;
        else o.value = (o.value + 1) & 0xffff;
        return o;
    };
    auto half = [&](const Inst &I, Phys p) {
        return I.op == Op::MOV && I.a.isReg(p) && !I.defs ? liveIndex(MF, I.b) : -1;
    };
    unsigned changed = 0;
    for (Block &B : MF.blocks) {
        std::optional<Operand> cur;
        std::optional<std::pair<int, int>> from; // the places DPTR was loaded from
        auto &insts = B.insts;
        for (size_t i = 0; i < insts.size(); ++i) {
            Inst &I = insts[i];
            if (I.op == Op::LABEL) {
                cur.reset();
                from.reset();
                continue;
            }
            if (int lo = half(I, DPL), hi = i + 1 < insts.size() ? half(insts[i + 1], DPH) : -1; lo >= 0 && hi >= 0) {
                if (from == std::pair{lo, hi}) {
                    insts.erase(insts.begin() + long(i), insts.begin() + long(i) + 2);
                    --i;
                    ++changed;
                    continue;
                }
                from = {lo, hi};
                cur.reset();
                ++i;
                continue;
            }
            if (from) {
                UseDef u = useDef(MF, I);
                // Writes by address may reach a register or slot.
                auto byAddress = [](const Operand &o) {
                    return o.kind == Operand::Dir || o.kind == Operand::Sym || o.kind == Operand::Bit ||
                           o.kind == Operand::BitSym || o.kind == Operand::IndR0 || o.kind == Operand::IndR1;
                };
                Roles ro = roles(I);
                if (u.all || u.def.test(unsigned(from->first)) || u.def.test(unsigned(from->second)) ||
                    (ro.aDef && byAddress(I.a)) || (ro.bDef && byAddress(I.b)))
                    from.reset();
            }
            if (I.op == Op::MOV && I.a.kind == Operand::Dptr && !I.defs && isConst(I.b)) {
                Operand v = I.b;
                if (cur && *cur == v) {
                    insts.erase(insts.begin() + long(i--));
                    ++changed;
                    continue;
                }
                if (cur && next(*cur) == v) {
                    Inst N(Op::INC, Operand::of(Operand::Dptr));
                    N.src = I.src;
                    N.uses = I.uses;
                    I = N;
                    ++changed;
                }
                cur = v;
                from.reset();
                continue;
            }
            if (I.op == Op::INC && I.a.kind == Operand::Dptr && !I.defs) {
                from.reset();
                if (cur) cur = next(*cur);
                continue;
            }
            // Reads through @dptr, @a+dptr and conditional branches keep it.
            bool reads = (I.op == Op::MOVX || I.op == Op::MOVC) && !I.defs && !I.a.isReg(DPL) && !I.a.isReg(DPH);
            if ((!reads && touchesDptr(I) && !isBranchOp(I.op)) || I.op == Op::SJMP || I.op == Op::LJMP ||
                I.op == Op::JMP || I.op == Op::JTAB) {
                cur.reset();
                from.reset();
            }
        }
    }
    return changed;
}

// The labels that jumps, branches and jump tables name.
static std::set<int> referencedLabels(const Function &MF) {
    std::set<int> referenced;
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts) {
            if (I.op == Op::JTAB)
                for (const Operand &o : I.srcs) referenced.insert(o.value);
            else if (I.op != Op::LABEL)
                for (const Operand *o : {&I.a, &I.b, &I.c})
                    if (o->kind == Operand::Label) referenced.insert(o->value);
        }
    return referenced;
}

unsigned threadJumps(Function &MF, const std::function<int(const Inst &)> &size) {
    std::vector<int> blockOf;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        int label = MF.blocks[b].label;
        if (label >= int(blockOf.size())) blockOf.resize(label + 1, -1);
        blockOf[label] = int(b);
    }
    // Estimated offset of each block, for the reach of short branches.
    std::vector<int> offset(MF.blocks.size() + 1, 0);
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        offset[b + 1] = offset[b];
        for (const Inst &I : MF.blocks[b].insts) offset[b + 1] += size(I);
    }
    auto known = [&](int label) { return label >= 0 && label < int(blockOf.size()) && blockOf[label] >= 0; };
    // Where control arriving at a label ends up first doing work: past
    // empty blocks it falls through and jumps it takes.
    auto resolve = [&](int label) {
        int result = label;
        for (int hops = 0; hops < 16; ++hops) {
            if (!known(result)) return label;
            const Inst *first = nullptr;
            for (size_t b = size_t(blockOf[result]); b < MF.blocks.size() && !first; ++b)
                for (const Inst &I : MF.blocks[b].insts)
                    if (I.op != Op::LABEL) {
                        first = &I;
                        break;
                    }
            if (!first || !(first->op == Op::SJMP || first->op == Op::LJMP) || first->a.kind != Operand::Label)
                return result;
            if (first->a.value == result) return label; // a loop of jumps
            result = first->a.value;
        }
        return label;
    };
    unsigned changed = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b)
        for (Inst &I : MF.blocks[b].insts) {
            Operand *t = I.c.kind == Operand::Label ? &I.c : I.b.kind == Operand::Label ? &I.b : I.a.kind == Operand::Label ? &I.a : nullptr;
            if (!t || I.op == Op::LABEL || I.op == Op::JTAB) continue;
            int to = resolve(t->value);
            if (to == t->value) continue;
            // A conditional branch out of reach would grow into a long form.
            bool conditional = I.op != Op::SJMP && I.op != Op::LJMP;
            if (conditional && std::abs(offset[size_t(blockOf[to])] - offset[b]) > 100) continue;
            t->value = to;
            ++changed;
        }
    if (!changed) return 0;
    // Drop jump-only blocks that nothing reaches any more.
    std::set<int> referenced = referencedLabels(MF);
    for (size_t b = 1; b < MF.blocks.size(); ++b) {
        Block &B = MF.blocks[b];
        auto first = std::find_if(B.insts.begin(), B.insts.end(), [](const Inst &I) { return I.op != Op::LABEL; });
        if (first == B.insts.end() || !(first->op == Op::SJMP || first->op == Op::LJMP) || std::next(first) != B.insts.end())
            continue;
        if (referenced.count(B.label)) continue;
        bool labelsReferenced = false;
        for (const Inst &I : B.insts)
            if (I.op == Op::LABEL && referenced.count(I.a.value)) labelsReferenced = true;
        if (labelsReferenced) continue;
        // Reached by falling in from the previous block?
        const Block &P = MF.blocks[b - 1];
        auto last = std::find_if(P.insts.rbegin(), P.insts.rend(), [](const Inst &I) { return I.op != Op::LABEL; });
        bool fallsIn = last == P.insts.rend() ||
                       !(last->op == Op::SJMP || last->op == Op::LJMP || last->op == Op::RET || last->op == Op::RETI ||
                         last->op == Op::JMP || last->op == Op::JTAB);
        if (fallsIn) continue;
        B.insts.erase(first);
    }
    return changed;
}

unsigned useDjnz(Function &MF) {
    if (MF.naked) return 0;
    std::set<int> referenced = referencedLabels(MF);
    // The jump of "jz out; sjmp loop; out:" after the end of block b, if
    // nothing but the jz falling through reaches it.
    auto jumpBack = [&](size_t b, const Operand &out) -> std::vector<Inst> * {
        std::vector<Inst> *found = nullptr;
        for (++b; b < MF.blocks.size(); ++b)
            for (const Inst &I : MF.blocks[b].insts) {
                if (I.op == Op::LABEL) {
                    if (found && I.a == out) return found->back().op == Op::SJMP ? found : nullptr;
                    if (!found && referenced.count(I.a.value)) return nullptr;
                } else if (found || I.op != Op::SJMP || I.a.kind != Operand::Label) {
                    return nullptr;
                } else {
                    found = &MF.blocks[b].insts;
                }
            }
        return nullptr;
    };
    unsigned changed = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        auto &insts = MF.blocks[b].insts;
        for (size_t i = 0; i + 2 < insts.size(); ++i) {
            const Inst &D = insts[i], &L = insts[i + 1], &J = insts[i + 2];
            if (D.op != Op::DEC || D.defs || L.op != Op::MOV || !L.a.isReg(A) || L.defs ||
                (J.op != Op::JNZ && J.op != Op::JZ))
                continue;
            int x = liveIndex(MF, D.a);
            if (x < 0 || x != liveIndex(MF, L.b) || !deadAfter(MF, b, i + 2, A)) continue;
            Operand loop = J.a;
            if (J.op == Op::JZ) {
                auto *back = i + 3 == insts.size() ? jumpBack(b, J.a) : nullptr;
                if (!back) continue;
                loop = back->back().a;
                back->pop_back();
            }
            Inst N(Op::DJNZ, D.a, loop);
            N.src = J.src;
            N.uses = D.uses | L.uses;
            insts[i] = N;
            insts.erase(insts.begin() + long(i) + 1, insts.begin() + long(i) + 3);
            ++changed;
        }
    }
    return changed;
}

unsigned invertBranches(Function &MF) {
    // Take liveness before any branches are redirected. The jump
    // they skip is only erased after this walk.
    computeCFG(MF);
    auto live = liveInputs(MF);
    unsigned folded = 0;
    std::set<int> referenced = referencedLabels(MF);
    // The code in order, as instructions and labels.
    struct Item {
        size_t block, index;
        int label; // -1 for an instruction
    };
    std::vector<Item> code;
    for (size_t b = 0; b < MF.blocks.size(); ++b)
        for (size_t i = 0; i < MF.blocks[b].insts.size(); ++i) {
            const Inst &I = MF.blocks[b].insts[i];
            code.push_back({b, i, I.op == Op::LABEL ? int(I.a.value) : -1});
        }
    auto inst = [&](size_t k) -> Inst & { return MF.blocks[code[k].block].insts[code[k].index]; };
    std::vector<size_t> dropped;
    for (size_t k = 0; k < code.size(); ++k) {
        if (code[k].label >= 0) continue;
        Inst &J = inst(k);
        Op inverse;
        switch (J.op) {
        case Op::CJNE: inverse = Op::JZ; break;
        case Op::JZ: inverse = Op::JNZ; break;
        case Op::JNZ: inverse = Op::JZ; break;
        case Op::JC: inverse = Op::JNC; break;
        case Op::JNC: inverse = Op::JC; break;
        case Op::JB: inverse = Op::JNB; break;
        case Op::JNB: inverse = Op::JB; break;
        default: continue;
        }
        Operand &target = J.op == Op::CJNE ? J.c : J.op == Op::JB || J.op == Op::JNB ? J.b : J.a;
        if (target.kind != Operand::Label) continue;
        // Only the branch falling through may reach the jump.
        size_t j = k + 1;
        while (j < code.size() && code[j].label >= 0 && !referenced.count(code[j].label)) ++j;
        if (j == code.size() || code[j].label >= 0) continue;
        const Inst &Jump = inst(j);
        if ((Jump.op != Op::SJMP && Jump.op != Op::LJMP) || Jump.a.kind != Operand::Label) continue;
        bool over = false;
        for (size_t l = j + 1; l < code.size() && code[l].label >= 0; ++l) over |= code[l].label == target.value;
        if (!over) continue;
        if (J.op == Op::CJNE) {
            // CJNE has no inverse. For a register operand, XRL A,Rn
            // followed by JZ saves two bytes. It destroys A and leaves
            // carry unchanged, so both results must die on both edges.
            const Block &B = MF.blocks[code[k].block];
            if (!J.a.isReg(A) || !J.b.isVReg() || code[k].index + 1 != B.insts.size()) continue;
            unsigned n = livePlaces(MF);
            if (std::any_of(B.succs.begin(), B.succs.end(),
                            [&](int s) { return live[s][n - 2] || live[s][n - 1]; })) continue;
            J.op = Op::XRL;
            J.c = {};
            inst(j).op = inverse;
            ++folded;
            k = j;
            continue;
        }
        J.op = inverse;
        target = Jump.a;
        dropped.push_back(j);
    }
    for (auto it = dropped.rbegin(); it != dropped.rend(); ++it) {
        auto &insts = MF.blocks[code[*it].block].insts;
        insts.erase(insts.begin() + long(code[*it].index));
    }
    return folded + unsigned(dropped.size());
}

unsigned inlineReturns(Function &MF) {
    if (MF.interrupt || MF.critical || MF.naked) return 0;
    std::vector<const Inst *> retOf; // label -> its block's first instruction if that is a ret
    for (const Block &B : MF.blocks) {
        auto it = std::find_if(B.insts.begin(), B.insts.end(), [](const Inst &I) { return I.op != Op::LABEL; });
        if (B.label >= int(retOf.size())) retOf.resize(B.label + 1, nullptr);
        retOf[B.label] = it != B.insts.end() && it->op == Op::RET ? &*it : nullptr;
    }
    unsigned replaced = 0;
    for (Block &B : MF.blocks)
        for (Inst &I : B.insts)
            if ((I.op == Op::SJMP || I.op == Op::LJMP) && I.a.kind == Operand::Label && I.a.value < int(retOf.size()) &&
                retOf[I.a.value]) {
                I = *retOf[I.a.value];
                ++replaced;
            }
    return replaced;
}

unsigned convertTailCalls(Function &MF) {
    if (MF.interrupt || MF.critical || MF.naked) return 0;
    std::vector<int> blockOf;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        int label = MF.blocks[b].label;
        if (label >= int(blockOf.size())) blockOf.resize(label + 1, -1);
        blockOf[label] = int(b);
    }
    // Whether execution from (b, i) reaches a ret through labels and jumps.
    auto returns = [&](size_t b, size_t i) {
        for (int hops = 0; hops < 8; ++hops) {
            const auto &insts = MF.blocks[b].insts;
            for (; i < insts.size() && insts[i].op == Op::LABEL; ++i) {
            }
            if (i == insts.size()) {
                if (++b == MF.blocks.size()) return false;
                i = 0;
                continue;
            }
            const Inst &I = insts[i];
            if (I.op == Op::RET) return true;
            if ((I.op == Op::SJMP || I.op == Op::LJMP) && I.a.kind == Operand::Label && I.a.value < int(blockOf.size()) &&
                blockOf[I.a.value] >= 0) {
                b = size_t(blockOf[I.a.value]);
                i = 0;
                continue;
            }
            return false;
        }
        return false;
    };
    unsigned converted = 0;
    for (size_t b = 0; b < MF.blocks.size(); ++b) {
        auto &insts = MF.blocks[b].insts;
        for (size_t k = 0; k < insts.size(); ++k) {
            if (insts[k].op != Op::LCALL || insts[k].a.kind != Operand::Func || !returns(b, k + 1)) continue;
            if (std::any_of(insts.begin() + long(k) + 1, insts.end(), [](const Inst &I) { return I.op == Op::LABEL; }))
                continue;
            insts[k].op = Op::LJMP;
            // What followed only led to the ret.
            insts.erase(insts.begin() + long(k) + 1, insts.end());
            ++converted;
            break;
        }
    }
    return converted;
}

} // namespace mcc51

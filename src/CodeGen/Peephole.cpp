// Post-allocation clean-ups on mcc51 machine IR. See Peephole.h.
#include "CodeGen/Peephole.h"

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

unsigned removeRedundantAccMoves(Function &MF) {
    unsigned removed = 0;
    for (Block &Bk : MF.blocks) {
        AccState s;
        std::vector<Inst> out;
        out.reserve(Bk.insts.size());
        for (Inst &I : Bk.insts) {
            switch (I.op) {
            case Op::LABEL:
            case Op::ASM:
            case Op::TEXT:
            case Op::LCALL:
            case Op::PCOPY:
                s.clear();
                out.push_back(std::move(I));
                continue;
            default:
                break;
            }
            if (I.op == Op::MOV && I.a.isReg(A)) {
                Key k = keyOf(MF, I.b);
                if (k.kind != Key::None && s.holds(k) && !(I.defs & ~bit(A))) {
                    ++removed;
                    continue;
                }
                s.clear();
                if (k.kind != Key::None) s.same.push_back(k);
                out.push_back(std::move(I));
                continue;
            }
            if (I.op == Op::CLR && I.a.isReg(A)) {
                s.clear();
                s.same.push_back({Key::Imm, 0});
                out.push_back(std::move(I));
                continue;
            }
            if (I.op == Op::MOV && I.b.isReg(A)) {
                Key k = keyOf(MF, I.a);
                if ((k.kind == Key::Phys || k.kind == Key::Slot) && s.holds(k) && !I.defs) {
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
    }
    return removed;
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

// Assembly emission for mcc51 machine IR (sdas8051 syntax), with operand
// legalization and branch relaxation.
#include "CodeGen/Emit.h"

#include <llvm/Support/Format.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <map>

using namespace mcc51::mir;

namespace mcc51 {

namespace {

// Resolved operand kinds for encoding.
enum class RK { None, A, B, C, Rn, Dir, Imm, Imm16, IndRi, Dptr, IndDptr, AtADptr, Bit, Label, Code };

struct ROp {
    RK kind = RK::None;
    std::string text;      // assembler spelling in this kind
    std::string direct;    // direct-address spelling when kind == Rn (or B)
    int reg = -1;          // Rn number
    int label = -1;
    bool slot = false;     // a frame byte, which only this function accesses
};

const char *opName(Op op) {
    switch (op) {
    case Op::MOV: return "mov"; case Op::MOVX: return "movx"; case Op::MOVC: return "movc";
    case Op::ADD: return "add"; case Op::ADDC: return "addc"; case Op::SUBB: return "subb";
    case Op::ANL: return "anl"; case Op::ORL: return "orl"; case Op::XRL: return "xrl";
    case Op::INC: return "inc"; case Op::DEC: return "dec"; case Op::CLR: return "clr";
    case Op::CPL: return "cpl"; case Op::SETB: return "setb"; case Op::RL: return "rl";
    case Op::RLC: return "rlc"; case Op::RR: return "rr"; case Op::RRC: return "rrc";
    case Op::SWAP: return "swap"; case Op::XCH: return "xch"; case Op::MUL: return "mul";
    case Op::DIV: return "div"; case Op::DA: return "da"; case Op::PUSH: return "push";
    case Op::POP: return "pop"; case Op::JZ: return "jz"; case Op::JNZ: return "jnz";
    case Op::JC: return "jc"; case Op::JNC: return "jnc"; case Op::JB: return "jb";
    case Op::JNB: return "jnb"; case Op::CJNE: return "cjne"; case Op::DJNZ: return "djnz";
    case Op::SJMP: return "sjmp"; case Op::LJMP: return "ljmp"; case Op::JMP: return "jmp";
    case Op::LCALL: return "lcall"; case Op::RET: return "ret"; case Op::RETI: return "reti";
    case Op::NOP: return "nop";
    default: return "?";
    }
}

std::string hex2(int v) {
    std::string s;
    llvm::raw_string_ostream(s) << llvm::format("0x%02x", v & 0xff);
    return s;
}
std::string hex4(int v) {
    std::string s;
    llvm::raw_string_ostream(s) << llvm::format("0x%04x", v & 0xffff);
    return s;
}

class FunctionEmitter {
public:
    FunctionEmitter(Context &C, const mir::Function &MF, std::set<int> &syms) : C(C), MF(MF), syms_(syms) {}
    std::string run(std::vector<EmitSite> *sites, BlockLines *blocks);
    int size(const Inst &I) {
        lines_.clear();
        emitInst(I);
        int n = 0;
        for (const Line &l : lines_) n += l.size;
        return n;
    }
    std::string text(const Inst &I) {
        lines_.clear();
        emitInst(I);
        std::string s;
        for (const Line &l : lines_) s += l.text + "\n";
        return s;
    }

private:
    Context &C;
    const mir::Function &MF;
    std::set<int> &syms_;

    struct Line {
        std::string text;     // without the branch target
        int size = 0;
        int target = -1;      // label for relaxable branches
        Op op = Op::NOP;
        std::string condText; // for long conditional forms: the instruction up to the target
        bool isLabel = false;
        bool verbatim = false; // text printed as is (inline assembly, frame code)
        int label = -1;
        bool longForm = false;
        const Inst *table = nullptr; // JTAB, for trying two-byte sjmp entries
        int tableId = 0;
        int via = -1; // branch to the jump at the end of this line
        bool shared = false; // another branch uses our jump
        int shortSize = 0;
        bool site = false;     // lcall or ljmp that may become acall or ajmp
        bool paged = false;    // emitted as acall/ajmp (Context::shortSites)
    };
    std::vector<Line> lines_;
    int jumpTables_ = 0;

    std::string symExpr(int sym, int offset) {
        syms_.insert(sym);
        const std::string &s = C.sym(sym);
        if (offset == 0) return s;
        return "(" + s + " + " + hex4(offset) + ")";
    }
    std::string direct(int addr) { return hex2(addr); }
    int rnAddr(int n) const { return MF.bank * 8 + n; }

    ROp resolve(const Operand &o) {
        ROp r;
        switch (o.kind) {
        case Operand::VReg: {
            const Loc &l = MF.locs.at(o.value);
            if (l.kind == Loc::Reg) {
                r.kind = RK::Rn;
                r.reg = l.index;
                r.text = std::string("r") + char('0' + l.index);
                r.direct = direct(rnAddr(l.index));
            } else {
                r.kind = RK::Dir;
                r.slot = true;
                r.text = direct(int(MF.slotBase + l.index));
            }
            return r;
        }
        case Operand::Reg:
            switch (Phys(o.value)) {
            case A: r.kind = RK::A; r.text = "a"; r.direct = "acc"; return r;
            case B: r.kind = RK::B; r.text = "b"; r.direct = "b"; return r;
            case DPL: r.kind = RK::Dir; r.text = "dpl"; return r;
            case DPH: r.kind = RK::Dir; r.text = "dph"; return r;
            case CY: r.kind = RK::C; r.text = "c"; return r;
            default:
                r.kind = RK::Rn;
                r.reg = o.value;
                r.text = std::string("r") + char('0' + o.value);
                r.direct = direct(rnAddr(o.value));
                return r;
            }
        case Operand::Imm:
            if (o.part == 2) { r.kind = RK::Imm16; r.text = "#" + hex4(o.value); }
            else { r.kind = RK::Imm; r.text = "#" + hex2(o.value); }
            return r;
        case Operand::ImmSym: {
            std::string e = symExpr(o.sym, o.offset);
            r.kind = o.part == 2 ? RK::Imm16 : RK::Imm;
            if (o.part == 1) r.text = "#(" + e + " >> 8)";
            else r.text = "#" + e;
            return r;
        }
        case Operand::Dir: r.kind = RK::Dir; r.text = direct(o.value); return r;
        case Operand::Sym: r.kind = RK::Dir; r.text = symExpr(o.sym, o.offset); return r;
        case Operand::Bit: r.kind = RK::Bit; r.text = hex2(o.value); return r;
        case Operand::BitSym: r.kind = RK::Bit; r.text = symExpr(o.sym, o.offset); return r;
        case Operand::Label: r.kind = RK::Label; r.label = o.value; return r;
        case Operand::Func: r.kind = RK::Code; r.text = C.sym(o.sym); return r;
        case Operand::IndR0: r.kind = RK::IndRi; r.text = "@r0"; return r;
        case Operand::IndR1: r.kind = RK::IndRi; r.text = "@r1"; return r;
        case Operand::IndDptr: r.kind = RK::IndDptr; r.text = "@dptr"; return r;
        case Operand::AtADptr: r.kind = RK::AtADptr; r.text = "@a+dptr"; return r;
        case Operand::Dptr: r.kind = RK::Dptr; r.text = "dptr"; return r;
        case Operand::None: return r;
        }
        return r;
    }

    // Spell an operand in a position that only accepts a direct address.
    static std::string asDirect(const ROp &r) {
        if (r.kind == RK::Rn || r.kind == RK::A || r.kind == RK::B) return r.direct;
        return r.text;
    }

    void add(const std::string &text, int size) {
        Line l;
        l.text = text;
        l.size = size;
        lines_.push_back(l);
    }
    void addBranch(Op op, const std::string &prefix, int label, int shortSize) {
        Line l;
        l.op = op;
        l.condText = prefix;
        l.target = label;
        l.size = l.shortSize = shortSize;
        l.paged = C.shortSites.count({MF.name, int(lines_.size())}) != 0;
        lines_.push_back(l);
    }
    // lcall or ljmp to a symbol; acall or ajmp when chosen.
    void addFar(const std::string &op, const std::string &target) {
        Line l;
        l.site = true;
        l.paged = C.shortSites.count({MF.name, int(lines_.size())}) != 0;
        l.text = (l.paged ? (op == "lcall" ? "acall\t" : "ajmp\t") : op + "\t") + target;
        l.size = l.paged ? 2 : 3;
        lines_.push_back(l);
    }
    void emitInst(const Inst &I);
    void shortenBranches();
    void emitMove(const ROp &d, const ROp &s);
};

void FunctionEmitter::emitMove(const ROp &d, const ROp &s) {
    std::string op = "mov\t";
    auto sz = [](const ROp &r) {
        switch (r.kind) {
        case RK::Dir: case RK::Imm: case RK::Bit: return 1;
        case RK::Imm16: return 2;
        default: return 0;
        }
    };
    if (d.kind == RK::Rn && s.kind == RK::Rn && d.reg == s.reg) return;
    // A device register or volatile object moved to itself is still accessed.
    if (d.kind == RK::Dir && s.kind == RK::Dir && d.slot && s.slot && d.text == s.text) return;
    if (d.kind == RK::A && s.kind == RK::A) return;
    if (d.kind == RK::Rn && s.kind == RK::Rn) {
        add(op + d.text + "," + s.direct, 2);
        return;
    }
    if (d.kind == RK::Dptr) {
        add(op + "dptr," + s.text, 3);
        return;
    }
    if (d.kind == RK::C || s.kind == RK::C) {
        add(op + d.text + "," + s.text, 2);
        return;
    }
    // B as a plain direct register.
    ROp dd = d, ss = s;
    if (dd.kind == RK::B) dd.kind = RK::Dir;
    if (ss.kind == RK::B) ss.kind = RK::Dir;
    int size = 1 + sz(dd) + sz(ss);
    if (dd.kind == RK::Dir && ss.kind == RK::Rn) size = 2;
    if (dd.kind == RK::Rn && ss.kind == RK::Dir) size = 2;
    add(op + dd.text + "," + ss.text, size);
}

void FunctionEmitter::emitInst(const Inst &I) {
    ROp a = resolve(I.a), b = resolve(I.b), c = resolve(I.c);
    std::string m = std::string(opName(I.op)) + "\t";
    switch (I.op) {
    case Op::LABEL:
        {
            Line l;
            l.isLabel = true;
            l.label = I.a.value;
            lines_.push_back(l);
        }
        return;
    case Op::JTAB: {
        // Index in A, below 86 for ljmp entries and below 128 for addresses.
        auto lab = [&](int l) { return MF.name + "$" + std::to_string(l); };
        std::string t = MF.name + "$jt" + std::to_string(jumpTables_++);
        Line l;
        l.verbatim = true;
        l.table = &I;
        l.tableId = jumpTables_ - 1;
        size_t n = I.srcs.size();
        if (I.a.value == 3) {
            l.text = "\tmov\tb,#0x03\n\tmul\tab\n\tmov\tdptr,#" + t + "\n\tjmp\t@a+dptr\n" + t + ":\n";
            for (const Operand &o : I.srcs) l.text += "\tljmp\t" + lab(o.value) + "\n";
            l.size = int(8 + 3 * n);
        } else {
            // Entries hold the low byte, then the high byte.
            l.text = "\tmov\tdptr,#" + t + "\n\trl\ta\n\tmov\tb,a\n\tinc\ta\n\tmovc\ta,@a+dptr\n"
                     "\txch\ta,b\n\tmovc\ta,@a+dptr\n\tmov\tdpl,a\n\tmov\tdph,b\n\tclr\ta\n\tjmp\t@a+dptr\n" +
                     t + ":\n";
            for (const Operand &o : I.srcs) l.text += "\t.byte\t" + lab(o.value) + ", (" + lab(o.value) + " >> 8)\n";
            l.size = int(18 + 2 * n);
        }
        lines_.push_back(l);
        return;
    }
    case Op::ASM:
    case Op::TEXT: {
        // Size for relaxation: unknown assembly counts as large, frame code
        // as at most three bytes a line.
        Line l;
        l.text = I.text;
        l.verbatim = true;
        l.size = 3 * int(std::count(I.text.begin(), I.text.end(), '\n') + 1);
        if (I.op == Op::ASM) l.size = std::max(l.size, 256);
        lines_.push_back(l);
        return;
    }
    case Op::MOV:
        // The same but for a byte: neither changes the carry.
        if (a.kind == RK::A && I.b.kind == Operand::Imm && (I.b.value & 0xff) == 0) {
            add("clr\ta", 1);
            return;
        }
        return emitMove(a, b);
    case Op::MOVX:
        add(m + a.text + "," + b.text, 1);
        return;
    case Op::MOVC:
        add(m + "a,@a+dptr", 1);
        return;
    case Op::ADD: case Op::ADDC: case Op::SUBB: case Op::ANL: case Op::ORL: case Op::XRL: {
        if (a.kind == RK::A) {
            if (b.kind == RK::Rn || b.kind == RK::IndRi) add(m + "a," + b.text, 1);
            else if (b.kind == RK::A) add(m + "a,acc", 2);
            else add(m + "a," + (b.kind == RK::B ? std::string("b") : b.text), 2);
        } else if (a.kind == RK::C) {
            add(m + "c," + b.text, 2);
        } else {
            // dir op= A or #imm
            std::string dst = asDirect(a);
            if (b.kind == RK::A) add(m + dst + ",a", 2);
            else add(m + dst + "," + b.text, 3);
        }
        return;
    }
    case Op::INC: case Op::DEC:
        if (a.kind == RK::A || a.kind == RK::Rn || a.kind == RK::IndRi || a.kind == RK::Dptr) add(m + a.text, 1);
        else add(m + asDirect(a), 2);
        return;
    case Op::CLR: case Op::CPL: case Op::SETB:
        if (a.kind == RK::A || a.kind == RK::C) add(m + a.text, 1);
        else add(m + a.text, 2);
        return;
    case Op::RL: case Op::RLC: case Op::RR: case Op::RRC: case Op::SWAP: case Op::DA:
        add(m + "a", 1);
        return;
    case Op::MUL: case Op::DIV:
        add(m + "ab", 1);
        return;
    case Op::XCH:
        if (b.kind == RK::Rn || b.kind == RK::IndRi) add(m + "a," + b.text, 1);
        else add(m + "a," + asDirect(b), 2);
        return;
    case Op::PUSH: case Op::POP:
        add(m + asDirect(a), 2);
        return;
    case Op::JZ: case Op::JNZ: case Op::JC: case Op::JNC:
        addBranch(I.op, m, a.label, 2);
        return;
    case Op::JB: case Op::JNB:
        addBranch(I.op, std::string(opName(I.op)) + "\t" + a.text + ",", b.label, 3);
        return;
    case Op::CJNE: {
        std::string x = a.kind == RK::Rn || a.kind == RK::A || a.kind == RK::IndRi ? a.text : asDirect(a);
        std::string y = b.kind == RK::Imm ? b.text : asDirect(b);
        if (a.kind != RK::A && b.kind != RK::Imm) {
            // cjne needs A or an immediate; selection only produces these.
            x = "a";
        }
        addBranch(I.op, "cjne\t" + x + "," + y + ",", c.label, 3);
        return;
    }
    case Op::DJNZ:
        if (a.kind == RK::Rn) addBranch(I.op, "djnz\t" + a.text + ",", b.label, 2);
        else addBranch(I.op, "djnz\t" + asDirect(a) + ",", b.label, 3);
        return;
    case Op::SJMP: case Op::LJMP:
        if (a.kind == RK::Label) addBranch(Op::SJMP, "sjmp\t", a.label, 2);
        else addFar("ljmp", a.text);
        return;
    case Op::JMP:
        add("jmp\t@a+dptr", 1);
        return;
    case Op::LCALL:
        addFar("lcall", a.text);
        return;
    case Op::RET: add("ret", 1); return;
    case Op::RETI: add("reti", 1); return;
    case Op::NOP: add("nop", 1); return;
    case Op::PCOPY:
        add("; unlowered parallel copy", 0);
        return;
    }
}

// Once all branches fit, shortening can only bring their targets closer.
// Keep the original offsets throughout, also for the next page-link pass
// which will recompute them with that pass's acall and ajmp choices.
void FunctionEmitter::shortenBranches() {
    std::map<int, long> labels;
    std::map<long, int> jumps; // address of an unconditional jump -> line
    const bool hasAsm = std::any_of(MF.blocks.begin(), MF.blocks.end(), [](const Block &B) {
        return std::any_of(B.insts.begin(), B.insts.end(), [](const Inst &I) { return I.op == Op::ASM; });
    });
    long pc = 0;
    for (size_t i = 0; i < lines_.size(); ++i) {
        const Line &l = lines_[i];
        if (l.isLabel) labels[l.label] = pc;
        pc += l.size;
        if (l.longForm || (l.op == Op::SJMP && l.target >= 0))
            jumps[pc - (l.longForm && !l.paged ? 3 : 2)] = int(i);
    }
    pc = 0;
    for (Line &l : lines_) {
        long end = pc + l.shortSize;
        pc += l.size;
        if (l.table) {
            // Try a table ending at its old end. Removing extra bytes
            // before it only shortens backward displacements.
            const auto &targets = l.table->srcs;
            long next = pc - 2 * long(targets.size());
            bool fits = true;
            for (const Operand &o : targets) {
                next += 2;
                long disp = labels.at(o.value) - next;
                if (disp < -128 || disp > 127) fits = false;
            }
            const std::string t = MF.name + "$jt" + std::to_string(l.tableId);
            // Shorter still: entries of one byte, the distance from the
            // table to the target. A target before the table or more than
            // 255 bytes on takes a jump behind the entries. The assembler
            // would cut off a longer distance without a word, and the size
            // of inline assembly is a guess, so not in a function with any.
            const long n = long(targets.size());
            std::vector<int> far;
            auto behind = [&] { return n + 3 * long(far.size()); }; // entries and jumps
            auto isFar = [&](int label) { return std::find(far.begin(), far.end(), label) != far.end(); };
            for (bool again = true; again;) {
                again = false;
                for (const Operand &o : targets) {
                    const long after = labels.at(o.value) - pc;
                    if (isFar(o.value) || (after >= 0 && after + behind() <= 255)) continue;
                    far.push_back(o.value);
                    again = true;
                }
            }
            if (!hasAsm && behind() <= 255 && 5 + behind() < (fits ? 5 + 2 * n : long(l.size))) {
                auto hop = [&](int label) {
                    return t + "$" + std::to_string(std::find(far.begin(), far.end(), label) - far.begin());
                };
                auto name = [&](int label) { return MF.name + "$" + std::to_string(label); };
                l.text = "\tmov\tdptr,#" + t + "\n\tmovc\ta,@a+dptr\n\tjmp\t@a+dptr\n" + t + ":\n";
                for (const Operand &o : targets)
                    l.text += "\t.byte\t" + (isFar(o.value) ? hop(o.value) : name(o.value)) + " - " + t + "\n";
                for (int label : far) l.text += hop(label) + ":\n\tljmp\t" + name(label) + "\n";
                l.size = int(5 + behind());
                continue;
            }
            if (!fits) continue;
            l.text = "\tmov\tdptr,#" + t + "\n\trl\ta\n\tjmp\t@a+dptr\n" + t + ":\n";
            for (const Operand &o : targets) l.text += "\tsjmp\t" + MF.name + "$" + std::to_string(o.value) + "\n";
            l.size = 5 + 2 * int(targets.size());
        } else if (!MF.interrupt && l.longForm && !l.shared && l.op != Op::SJMP) {
            // Jump straight to another branch's final jump. Pin that
            // jump so that it cannot itself become a short branch.
            for (auto it = jumps.lower_bound(end - 128); it != jumps.end() && it->first <= end + 127; ++it) {
                Line &other = lines_[it->second];
                if (&other == &l || other.target != l.target || other.via >= 0) continue;
                l.via = it->second;
                other.shared = true;
                break;
            }
        }
    }
}

std::string FunctionEmitter::run(std::vector<EmitSite> *sites, BlockLines *blocks) {
    std::map<size_t, const llvm::BasicBlock *> from; // by line
    for (const Block &B : MF.blocks)
        for (const Inst &I : B.insts) {
            if (blocks && I.src) from[lines_.size()] = I.src->getParent();
            emitInst(I);
        }

    // Drop jumps to the immediately following label.
    for (size_t i = 0; i < lines_.size(); ++i) {
        Line &l = lines_[i];
        if (l.op != Op::SJMP || l.target < 0) continue;
        for (size_t j = i + 1; j < lines_.size(); ++j) {
            if (lines_[j].isLabel) {
                if (lines_[j].label == l.target) {
                    l.size = 0;
                    l.target = -2; // deleted
                    break;
                }
                continue;
            }
            if (lines_[j].target == -2) continue; // an already deleted jump
            break;
        }
    }

    // Relaxation: grow branches until every displacement fits.
    for (bool changed = true; changed;) {
        changed = false;
        std::map<int, long> at;
        long pc = 0;
        std::vector<long> end(lines_.size());
        for (size_t i = 0; i < lines_.size(); ++i) {
            if (lines_[i].isLabel) at[lines_[i].label] = pc;
            pc += lines_[i].size;
            end[i] = pc;
        }
        for (size_t i = 0; i < lines_.size(); ++i) {
            Line &l = lines_[i];
            if (l.target < 0 || l.longForm) continue;
            long disp = at.at(l.target) - end[i];
            if (disp < -128 || disp > 127) {
                l.longForm = true;
                int jmp = l.paged ? 2 : 3; // ajmp or ljmp
                if (l.op == Op::SJMP) l.size = jmp;
                else if (l.op != Op::CJNE && l.op != Op::DJNZ) l.size = l.shortSize + jmp;
                else l.size = l.shortSize + 2 + jmp; // cjne/djnz + sjmp + ljmp
                changed = true;
            }
        }
    }

    if (MF.relaxBranches) shortenBranches();

    std::string out;
    llvm::raw_string_ostream os(out);
    // Ordinary symbols, so labels in inline assembly cannot end their scope.
    auto lab = [&](int l) { return MF.name + "$" + std::to_string(l); };
    int lineNo = 0; // lines written so far
    size_t counted = 0;
    auto here = [&]() {
        lineNo += int(std::count(out.begin() + long(counted), out.end(), '\n'));
        counted = out.size();
        return lineNo;
    };
    for (size_t li = 0; li < lines_.size(); ++li) {
        const Line &l = lines_[li];
        if (sites && l.site) sites->push_back({int(li), here()});
        if (l.isLabel) {
            os << lab(l.label) << ":\n";
            continue;
        }
        if (l.target == -2) continue;
        if (auto it = from.find(li); it != from.end() && l.size > 0) blocks->try_emplace(it->second, here());
        if (l.target >= 0) {
            auto shared = [&](size_t index) { return MF.name + "$via" + std::to_string(index); };
            if (l.longForm && l.via < 0) {
                // Invert the test to skip the far jump. Only cjne and
                // djnz lack an inverse and need an extra sjmp.
                int skip = l.paged ? 4 : 5;
                if (l.op == Op::CJNE || l.op == Op::DJNZ) {
                    os << "\t" << l.condText << ".+" << l.shortSize + 2 << "\n\tsjmp\t.+" << skip << "\n";
                } else if (l.op == Op::JB || l.op == Op::JNB) {
                    os << "\t" << (l.op == Op::JB ? "jnb" : "jb") << l.condText.substr(l.condText.find('\t'))
                       << ".+" << skip + 1 << "\n";
                } else if (l.op != Op::SJMP) {
                    const char *inv = l.op == Op::JZ ? "jnz" : l.op == Op::JNZ ? "jz" : l.op == Op::JC ? "jnc" : "jc";
                    os << "\t" << inv << "\t.+" << skip << "\n";
                }
                if (l.shared) os << shared(li) << ":\n";
                if (sites) sites->push_back({int(li), here()});
                os << (l.paged ? "\tajmp\t" : "\tljmp\t") << lab(l.target) << "\n";
            } else {
                if (l.shared) os << shared(li) << ":\n";
                os << "\t" << l.condText
                   << (l.via < 0 ? lab(l.target) : shared(l.via)) << "\n";
            }
            continue;
        }
        if (l.verbatim) {
            os << l.text;
            if (!l.text.empty() && l.text.back() != '\n') os << "\n";
            continue;
        }
        os << "\t" << l.text << "\n";
    }
    return out;
}

} // namespace

std::string emitFunctionBody(Context &C, const mir::Function &MF, std::set<int> &symsUsed,
                             std::vector<EmitSite> *sites, BlockLines *blocks) {
    FunctionEmitter E(C, MF, symsUsed);
    return E.run(sites, blocks);
}

int instSize(Context &C, const mir::Function &MF, const mir::Inst &I) {
    std::set<int> syms;
    FunctionEmitter E(C, MF, syms);
    return E.size(I);
}

std::string instText(Context &C, const mir::Function &MF, const mir::Inst &I) {
    std::set<int> syms;
    FunctionEmitter E(C, MF, syms);
    return E.text(I);
}

} // namespace mcc51

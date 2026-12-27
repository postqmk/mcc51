// mcc51 machine IR: MCS-51 instructions over byte-sized virtual registers.
//
// Instruction selection emits real 8051 instructions in which a virtual
// register stands for "Rn or a direct IRAM address". Allocation assigns each
// virtual register a register R0-R7 or a frame slot, both of which are legal
// in those operand positions (an Rn always has a direct address too), so no
// spill code is needed. A, B, C and DPTR are scratch within the expansion
// of one IR instruction.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace llvm {
class Instruction;
}

namespace mcc51::mir {

enum Phys : uint8_t {
    R0, R1, R2, R3, R4, R5, R6, R7,
    A, B, DPL, DPH, CY, // CY: the carry flag
    NumPhys
};
using PhysMask = uint32_t;
constexpr PhysMask bit(Phys p) { return PhysMask(1) << p; }
constexpr PhysMask kAllR = 0xff;
constexpr PhysMask kAllPhys = (PhysMask(1) << NumPhys) - 1;
const char *physName(Phys p);

// Argument and return registers, first byte first.
constexpr Phys kArgRegs[8] = {R7, R6, R5, R4, R3, R2, R1, R0};
// SDCC's convention, used only for calls to naked functions.
constexpr Phys kNakedArgRegs[4] = {DPL, DPH, B, A};

struct Operand {
    enum Kind : uint8_t {
        None,
        VReg,    // virtual byte register: Rn or direct after allocation
        Reg,     // physical register (Phys)
        Imm,     // #value
        Dir,     // direct address (number), e.g. an SFR or fixed IRAM byte
        Sym,     // direct address given by symbol + offset (IRAM or SFR)
        ImmSym,  // #byte of symbol + offset: part 0 low, 1 high, 2 whole 16 bits
        Bit,     // bit address (number)
        BitSym,  // bit address given by symbol
        Label,   // basic block label
        Func,    // code symbol for calls and jumps
        IndR0,   // @R0
        IndR1,   // @R1
        IndDptr, // @DPTR
        AtADptr, // @A+DPTR
        Dptr,    // DPTR as a 16-bit register
    };
    Kind kind = None;
    uint8_t part = 0;
    int32_t value = 0; // vreg id, Phys, immediate, address, label id
    int32_t sym = -1;  // interned symbol for Sym/ImmSym/BitSym/Func
    int32_t offset = 0;

    static Operand vreg(int v) { return {VReg, 0, v}; }
    static Operand reg(Phys p) { return {Reg, 0, p}; }
    static Operand imm(int v) { return {Imm, 0, v & 0xff}; }
    static Operand imm16(int v) { return {Imm, 2, v & 0xffff}; }
    static Operand dir(int a) { return {Dir, 0, a}; }
    static Operand symDir(int s, int off) { return {Sym, 0, 0, s, off}; }
    static Operand immSym(int s, int off, int part) { return {ImmSym, uint8_t(part), 0, s, off}; }
    static Operand bitAddr(int b) { return {Bit, 0, b}; }
    static Operand label(int l) { return {Label, 0, l}; }
    static Operand func(int s) { return {Func, 0, 0, s}; }
    static Operand of(Kind k) { return {k}; }

    bool isVReg() const { return kind == VReg; }
    bool isReg(Phys p) const { return kind == Reg && value == p; }
    bool isImm() const { return kind == Imm || kind == ImmSym; }
    bool operator==(const Operand &o) const {
        return kind == o.kind && part == o.part && value == o.value && sym == o.sym && offset == o.offset;
    }
    bool operator!=(const Operand &o) const { return !(*this == o); }
};

enum class Op : uint8_t {
    // 8051 instructions. Operand order follows the assembler: dst, src.
    MOV, MOVX, MOVC, ADD, ADDC, SUBB, ANL, ORL, XRL, INC, DEC, CLR, CPL, SETB,
    RL, RLC, RR, RRC, SWAP, XCH, MUL, DIV, DA, PUSH, POP,
    JZ, JNZ, JC, JNC, JB, JNB, CJNE, DJNZ, SJMP, LJMP, JMP, LCALL, RET, RETI, NOP,
    // Pseudo instructions.
    PCOPY, // parallel copy: dsts[i] <- srcs[i]
    LABEL, // block label
    ASM,   // inline assembly text, opaque
    TEXT,  // literal assembly emitted verbatim (prologue/epilogue glue)
    JTAB,  // jump through a table on the index in A: a = entry size (2 or 3), srcs = target labels
};

struct Inst {
    Op op;
    Operand a, b, c;
    std::vector<Operand> dsts, srcs; // PCOPY
    PhysMask defs = 0, uses = 0;     // implicit physical effects beyond operands
    PhysMask same = 0;               // LCALL: registers that equal A when it returns
    std::string text;                // ASM / TEXT
    const llvm::Instruction *src = nullptr;

    Inst(Op o, Operand x = {}, Operand y = {}, Operand z = {}) : op(o), a(x), b(y), c(z) {}
};

struct Block {
    int label = 0;
    std::vector<Inst> insts;
    std::vector<int> succs, preds; // block indices
    unsigned loopDepth = 0;
    double runs = 0; // estimated runs per pass of the event loop, set for the final passes
};

// Location of a virtual register after allocation.
struct Loc {
    enum Kind : uint8_t { Unassigned, Reg, Slot } kind = Unassigned;
    uint8_t index = 0; // Phys for Reg, slot number for Slot
};

struct Function {
    std::string name;    // assembler symbol, e.g. _keyboard_task
    std::string llvmName;
    std::string unit;
    std::vector<Block> blocks;
    int numVRegs = 0;
    std::vector<Loc> locs;
    unsigned numSlots = 0;     // IRAM frame bytes for virtual registers
    unsigned xframeSize = 0;   // XRAM frame bytes for allocas
    unsigned overflowArgs = 0; // argument bytes past R0, in a block after the slots
    unsigned slotBase = 0;     // IRAM address of slot 0, set by frame layout
    unsigned xframeBase = 0;   // offset into the XRAM overlay area
    bool naked = false, interrupt = false, critical = false;
    bool relaxBranches = false; // allow sharing jumps and shortening switch tables
    int vector = -1, bank = 0;
    std::vector<std::string> callees; // direct and possible indirect targets (symbols)
    PhysMask clobbers = kAllPhys;     // registers this function and its callees may change
    unsigned stackUse = 0;            // bytes pushed by this function itself, excluding calls

    int newVReg() { return numVRegs++; }
};

} // namespace mcc51::mir

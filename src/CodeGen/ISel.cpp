// Instruction selection: LLVM IR to mcc51 machine IR. See MIR.h.
#include "CodeGen/ISel.h"
#include "Program.h"
#include "Target.h"

#include <llvm/ADT/DenseSet.h>
#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/Analysis/DemandedBits.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/Dominators.h>
#include <llvm/Support/KnownBits.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/InlineAsm.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Operator.h>
#include <llvm/IR/PatternMatch.h>
#include <llvm/Support/raw_ostream.h>

#include <climits>
#include <cstdlib>

using namespace llvm;
using mcc51::mir::bit;
using mcc51::mir::Inst;
using mcc51::mir::kAllPhys;
using mcc51::mir::kAllR;
using mcc51::mir::kArgRegs;
using mcc51::mir::kNakedArgRegs;
using mcc51::mir::Op;
using mcc51::mir::Operand;
using mcc51::mir::Phys;
using mcc51::mir::PhysMask;
using enum mcc51::mir::Phys;

namespace mcc51 {

namespace {

// A constant pointer: symbol + offset, or a plain number.
struct PtrConst {
    int sym = -1;
    int64_t offset = 0;
    const GlobalVariable *gv = nullptr;
    const Function *fn = nullptr;
    unsigned space = AS_GENERIC; // address space of the pointer value
};

// How a load or store reaches memory.
struct Addr {
    enum Mode { Direct, Bit, XramConst, CodeConst, IdataConst, XramPtr, CodePtr, IdataPtr, GenericPtr } mode;
    Operand base; // Direct/Bit: symbol or number; *Const: ImmSym or Imm (16-bit)
    Operand lo, hi; // *Ptr: pointer bytes (physical for Xram/Code/Idata, generic otherwise)
    bool symIndex = false; // Xram/CodePtr: address is base (symbol) + lo:hi, formed in DPTR
    // CodePtr with symIndex: MOVC adds the low byte of lo * tableStride
    // to the table. Adjust DPH first if the product can exceed 255.
    bool byteIndex = false;
    Operand table;
    int tableOffset = 0;
    unsigned tableStride = 1;
    bool carryPage = false;
    int pageSym = -1; // XramPtr with symIndex: an object within one page (GlobalPlace::onePage)
    unsigned pageRoom = 0; // bytes from a constant XRAM address through this page and object
    bool genericXram = false; // XramPtr from a generic pointer: high byte needs +0x40
};

// Byte offset and type of an extractvalue/insertvalue element.
static std::pair<unsigned, Type *> aggregateElement(const DataLayout &DL, Type *T, ArrayRef<unsigned> idx) {
    unsigned off = 0;
    for (unsigned i : idx) {
        if (auto *ST = dyn_cast<StructType>(T)) {
            off += unsigned(DL.getStructLayout(ST)->getElementOffset(i).getFixedValue());
            T = ST->getElementType(i);
        } else {
            T = T->isArrayTy() ? T->getArrayElementType() : cast<VectorType>(T)->getElementType();
            off += i * unsigned(DL.getTypeAllocSize(T).getFixedValue());
        }
    }
    return {off, T};
}

class Selector {
public:
    Selector(Context &C, Function &F, mir::Function &MF) : C(C), F(F), MF(MF), DL(C.DL) {}
    bool run();

private:
    Context &C;
    Function &F;
    mir::Function &MF;
    const DataLayout &DL;
    DenseMap<const Value *, std::vector<int>> vals_;
    DenseMap<const Value *, KnownBits> known_;
    std::unique_ptr<AssumptionCache> assumptions_;
    std::unique_ptr<DominatorTree> domTree_;
    std::unique_ptr<DemandedBits> demanded_;
    DenseMap<const BasicBlock *, int> labelOf_;
    int nextLabel_ = 0;
    int cur_ = -1;
    std::map<const AllocaInst *, unsigned> allocaOffset_;
    int xframeSym_ = -1;
    const Instruction *srcInst_ = nullptr;
    bool failed_ = false;

    // --- emission ---
    Inst &emit(Op op, Operand a = {}, Operand b = {}, Operand c = {}) {
        MF.blocks[cur_].insts.emplace_back(op, a, b, c);
        Inst &I = MF.blocks[cur_].insts.back();
        I.src = srcInst_;
        return I;
    }
    int newLabel() { return nextLabel_++; }
    void startBlock(int label) {
        MF.blocks.emplace_back();
        cur_ = int(MF.blocks.size()) - 1;
        MF.blocks[cur_].label = label;
        emit(Op::LABEL, Operand::label(label));
    }
    // Conditional branch to label, continuing in a new fallthrough block.
    void branch(Op op, Operand a, Operand b, int label) {
        if (op == Op::CJNE) emit(op, a, b, Operand::label(label));
        else if (op == Op::JB || op == Op::JNB || op == Op::DJNZ) emit(op, a, Operand::label(label));
        else emit(op, Operand::label(label));
        startBlock(newLabel());
    }
    void jump(int label) { emit(Op::SJMP, Operand::label(label)); }

    void fail(const std::string &msg) {
        C.error(srcInst_ ? where(*srcInst_) : where(F), msg);
        failed_ = true;
    }

    // --- values ---
    unsigned sizeOf(const Value *V) { return C.byteSize(V->getType()); }
    const std::vector<int> &regs(const Value *V) {
        auto &r = vals_[V];
        if (r.empty()) {
            unsigned n = std::max(1u, sizeOf(V));
            for (unsigned i = 0; i < n; ++i) r.push_back(MF.newVReg());
        }
        return r;
    }
    Operand dst(const Value *V, unsigned i) { return Operand::vreg(regs(V)[i]); }
    Operand byteOf(const Value *V, unsigned i);
    bool ptrConst(const Constant *K, PtrConst &out);
    Operand ptrConstByte(const PtrConst &p, unsigned i);

    void copy(Operand d, Operand s) {
        if (d == s) return;
        Inst &I = emit(Op::PCOPY);
        I.dsts.push_back(d);
        I.srcs.push_back(s);
    }
    void movA(Operand s) {
        if (s.isReg(A)) return;
        emit(Op::MOV, Operand::reg(A), s);
    }
    void toA(const Value *V, unsigned i) { movA(byteOf(V, i)); }
    void fromA(Operand d) { emit(Op::MOV, d, Operand::reg(A)); }

    // --- instructions ---
    void select(Instruction &I);
    void selectBinary(BinaryOperator &I);
    void selectMul(BinaryOperator &I);
    void selectDiv(BinaryOperator &I);
    void selectShift(BinaryOperator &I);
    APInt demandedBits(Instruction &I);
    void rotate(bool left, unsigned k);
    void selectCast(CastInst &I);
    void selectICmp(ICmpInst &I);
    void selectSelect(SelectInst &I);
    struct Stream {
        const BasicBlock *latch;
        PtrConst primary, firstInput, secondInput; // DPTR, then any additional inputs
        Operand counter, savedPage;
        unsigned trips = 0;
    };
    DenseMap<const BasicBlock *, Stream> streams_;
    DenseMap<std::pair<const BasicBlock *, const BasicBlock *>, Operand> restorePage_;
    enum class Pointer { Primary, Secondary, PagedR0, PagedR1 };
    DenseMap<const Instruction *, Pointer> streamed_;
    DenseMap<const CondBrInst *, BasicBlock *> backedges_;
    DenseSet<const Instruction *> omitted_;
    DenseMap<SelectInst *, SmallVector<Instruction *, 4>> selectAddresses_;
    void findStreams();
    Instruction *pagedStream(LoadInst &first);
    void selectLoad(LoadInst &I);
    void selectStore(StoreInst &I);
    void selectGEP(GetElementPtrInst &I);
    void selectCall(CallInst &I);
    void selectTerminator(Instruction &I);
    void selectMemIntrinsic(MemIntrinsic &I);
    bool copyLoop(Addr &s, Addr *src, uint64_t n, Value *value);
    void phiCopies(const BasicBlock *from, const BasicBlock *to);

    // Compare-and-branch. Emits branches so control reaches T if the
    // predicate holds and F otherwise; next is the label placed after.
    void condBranch(Value *cond, int T, int Fl, int next);
    void compareBranch(CmpInst::Predicate pred, Value *x, Value *y, int T, int Fl, int next);
    // Carry := x < y (or x <= y with an initial borrow).
    void subtractCompare(Value *x, Value *y, bool isSigned, bool inclusive = false);
    std::optional<bool> addCompare(Value *x, Value *y, bool isSigned);
    bool foldableCompare(const Value *cond) const;
    // A boolean loaded from bit memory only to test it: jb/jnb at the test.
    bool fusedBitLoad(const Value *V, Operand *bit = nullptr);
    bool directRmw(const StoreInst *S, const LoadInst **L = nullptr, const BinaryOperator **B = nullptr);
    bool directRmwPart(const Instruction &I);
    // A GEP of a placed object plus one 16-bit index, used only as
    // the address of loads and stores. Only CODE byte reads can scale it.
    struct FoldedGEP {
        PtrConst base;
        const Value *index = nullptr; // i16, or the i8 source of a zext
        const ZExtInst *zext = nullptr;
        unsigned stride = 1;
    };
    bool foldedGEP(const Value *V, FoldedGEP *out = nullptr);
    bool zextOnlyForFoldedGEPs(const Instruction &I);

    Addr address(Value *ptr, unsigned as);
    void loadBytes(Addr &a, const std::vector<Operand> &out, bool isVolatile);
    void storeBytes(Addr &a, const std::vector<Operand> &in, bool isVolatile);
    void setDptr(Addr &a);

    void addConst16(std::vector<Operand> &bytes, Operand x0, Operand x1, int64_t k, Operand d0, Operand d1);
};

bool Selector::ptrConst(const Constant *K, PtrConst &out) {
    if (auto *GV = dyn_cast<GlobalVariable>(K)) {
        auto it = C.globals.find(GV);
        if (it == C.globals.end()) return false;
        out.sym = it->second.sym;
        out.gv = GV;
        out.space = GV->getAddressSpace();
        out.offset = 0;
        return true;
    }
    if (auto *Fn = dyn_cast<Function>(K)) {
        out.sym = C.funcSym(Fn);
        out.fn = Fn;
        out.space = AS_PROGRAM;
        return true;
    }
    if (isa<ConstantPointerNull>(K)) {
        out.sym = -1;
        out.offset = 0;
        out.space = K->getType()->getPointerAddressSpace();
        return true;
    }
    if (auto *CE = dyn_cast<ConstantExpr>(K)) {
        switch (CE->getOpcode()) {
        case Instruction::GetElementPtr: {
            auto *GEP = cast<GEPOperator>(CE);
            APInt off(16, 0);
            if (!GEP->accumulateConstantOffset(DL, off)) return false;
            if (!ptrConst(cast<Constant>(GEP->getPointerOperand()), out)) return false;
            out.offset += off.getSExtValue();
            return true;
        }
        case Instruction::AddrSpaceCast: {
            if (!ptrConst(CE->getOperand(0), out)) return false;
            unsigned to = CE->getType()->getPointerAddressSpace();
            // A numeric XDATA address moves between windows; null stays null.
            if (out.sym < 0 && out.offset != 0) {
                if (out.space == AS_XDATA && to == AS_GENERIC) out.offset += kGenericXdataBase;
                else if (out.space == AS_GENERIC && to == AS_XDATA) out.offset -= kGenericXdataBase;
            }
            out.space = to;
            return true;
        }
        case Instruction::BitCast:
            return ptrConst(CE->getOperand(0), out);
        case Instruction::IntToPtr:
            if (auto *CI = dyn_cast<ConstantInt>(CE->getOperand(0))) {
                out.sym = -1;
                out.offset = CI->getZExtValue();
                out.space = CE->getType()->getPointerAddressSpace();
                return true;
            }
            return false;
        default:
            return false;
        }
    }
    return false;
}

// Byte i of a constant pointer as a value of its own address space.
Operand Selector::ptrConstByte(const PtrConst &p, unsigned i) {
    int64_t adjust = 0;
    if (p.gv && p.space == AS_GENERIC) {
        const GlobalPlace &place = C.globals.at(p.gv);
        if (place.kind == GlobalPlace::Xram) adjust = kGenericXdataBase;
        if (place.kind == GlobalPlace::Data || place.kind == GlobalPlace::Idata ||
            place.kind == GlobalPlace::Sfr || place.kind == GlobalPlace::Bit) {
            fail("address of IRAM object '" + p.gv->getName().str() + "' cannot be a generic pointer");
            return Operand::imm(0);
        }
        if (place.absolute && place.kind == GlobalPlace::Xram &&
            place.addr + p.offset + kGenericXdataBase >= kGenericXdataEnd) {
            fail("XDATA address of '" + p.gv->getName().str() + "' is outside the generic pointer map");
        }
    }
    if (p.sym < 0) return Operand::imm(int((p.offset >> (8 * i)) & 0xff));
    if (i > 1) return Operand::imm(0);
    return Operand::immSym(p.sym, int(p.offset + adjust), int(i));
}

Operand Selector::byteOf(const Value *V, unsigned i) {
    if (auto *CI = dyn_cast<ConstantInt>(V)) {
        APInt v = CI->getValue();
        if (i * 8 >= v.getBitWidth()) return Operand::imm(0);
        return Operand::imm(int(v.extractBitsAsZExtValue(std::min(8u, v.getBitWidth() - i * 8), i * 8)));
    }
    if (isa<UndefValue>(V) || isa<PoisonValue>(V) || isa<ConstantAggregateZero>(V)) return Operand::imm(0);
    if (auto *K = dyn_cast<Constant>(V); K && K->getType()->isAggregateType()) {
        // Find the element that holds byte i.
        Type *T = K->getType();
        unsigned n = T->isStructTy() ? T->getStructNumElements() : unsigned(T->getArrayNumElements());
        for (unsigned e = 0; e < n; ++e) {
            auto [off, ET] = aggregateElement(DL, T, {e});
            unsigned size = unsigned(DL.getTypeAllocSize(ET).getFixedValue());
            if (i >= off && i < off + size) return byteOf(K->getAggregateElement(e), i - off);
        }
        return Operand::imm(0); // padding
    }
    if (auto *K = dyn_cast<Constant>(V)) {
        if (K->getType()->isPointerTy() || isa<ConstantExpr>(K)) {
            PtrConst p;
            const Constant *base = K;
            if (auto *CE = dyn_cast<ConstantExpr>(K); CE && CE->getOpcode() == Instruction::PtrToInt)
                base = CE->getOperand(0);
            if (ptrConst(base, p)) return ptrConstByte(p, i);
        }
        fail("unsupported constant expression");
        return Operand::imm(0);
    }
    if (auto *AI = dyn_cast<AllocaInst>(V)) {
        // Allocas live in this function's XRAM frame, addressed generically.
        auto it = allocaOffset_.find(AI);
        if (it == allocaOffset_.end()) {
            fail("dynamic alloca");
            return Operand::imm(0);
        }
        if (i > 1) return Operand::imm(0);
        return Operand::immSym(xframeSym_, int(it->second + kGenericXdataBase), int(i));
    }
    // A byte whose bits are all known is that constant, wherever the value
    // is used: zext's upper bytes, shl's lower bytes, masked bytes. Only
    // integers: LLVM's pointer bits are addresses in the pointer's own
    // space, and casts to generic rebase them (tests/exec/knownbytes.c).
    if (auto *IT = dyn_cast<IntegerType>(V->getType()); IT && i * 8 < IT->getBitWidth()) {
        auto it = known_.find(V);
        if (it == known_.end()) it = known_.try_emplace(V, computeKnownBits(V, DL)).first;
        unsigned w = std::min(8u, IT->getBitWidth() - i * 8);
        KnownBits kb = it->second.extractBits(w, i * 8);
        if (kb.isConstant()) return Operand::imm(int(kb.getConstant().getZExtValue()));
    }
    const auto &r = regs(V);
    if (i >= r.size()) return Operand::imm(0);
    return Operand::vreg(r[i]);
}

// d = x + k for 16-bit values given as bytes.
void Selector::addConst16(std::vector<Operand> &, Operand x0, Operand x1, int64_t k, Operand d0, Operand d1) {
    int lo = int(k & 0xff), hi = int((k >> 8) & 0xff);
    if (lo == 0) {
        copy(d0, x0);
        if (hi == 0) {
            copy(d1, x1);
        } else {
            movA(x1);
            emit(Op::ADD, Operand::reg(A), Operand::imm(hi));
            fromA(d1);
        }
        return;
    }
    movA(x0);
    emit(Op::ADD, Operand::reg(A), Operand::imm(lo));
    fromA(d0);
    movA(x1);
    emit(Op::ADDC, Operand::reg(A), Operand::imm(hi));
    fromA(d1);
}

bool Selector::run() {
    MF.name = C.asmName(F);
    MF.llvmName = F.getName().str();
    MF.unit = unitOf(F);
    MF.naked = F.hasFnAttribute(Attribute::Naked);
    MF.interrupt = F.hasFnAttribute(kAttrInterrupt);
    MF.critical = F.hasFnAttribute(kAttrCritical);
    if (MF.interrupt) MF.vector = std::stoi(F.getFnAttribute(kAttrInterrupt).getValueAsString().str());
    if (F.hasFnAttribute(kAttrUsing)) MF.bank = std::stoi(F.getFnAttribute(kAttrUsing).getValueAsString().str());
    xframeSym_ = C.intern("__xf" + MF.name);

    // Static allocas get offsets in the XRAM frame.
    unsigned xoff = 0;
    for (Instruction &I : F.getEntryBlock())
        if (auto *AI = dyn_cast<AllocaInst>(&I))
            if (AI->isStaticAlloca()) {
                allocaOffset_[AI] = xoff;
                xoff += unsigned(AI->getAllocationSize(DL)->getFixedValue());
            }
    MF.xframeSize = xoff;

    if (!MF.naked && F.size() > 1) findStreams();
    for (BasicBlock &BB : F) labelOf_[&BB] = newLabel();

    for (BasicBlock &BB : F) {
        startBlock(labelOf_[&BB]);
        if (&BB == &F.getEntryBlock() && !MF.naked) {
            // Incoming arguments: parallel copy from the argument registers.
            Inst I(Op::PCOPY);
            std::vector<std::pair<Operand, Operand>> overflow;
            unsigned k = 0;
            for (Argument &Arg : F.args()) {
                unsigned n = sizeOf(&Arg);
                for (unsigned b = 0; b < n; ++b, ++k) {
                    if (k >= 8) {
                        // Overflow bytes arrive in a block after this frame.
                        MF.overflowArgs = std::max(MF.overflowArgs, k - 7);
                        if (!Arg.use_empty())
                            overflow.push_back({dst(&Arg, b), Operand::symDir(C.intern("__oa" + MF.name), int(k - 8))});
                        continue;
                    }
                    if (Arg.use_empty()) continue;
                    I.dsts.push_back(dst(&Arg, b));
                    I.srcs.push_back(Operand::reg(C.argumentReg(&F, k)));
                }
            }
            if (!I.dsts.empty()) MF.blocks[cur_].insts.push_back(std::move(I));
            // Only now are the argument registers free to receive these.
            for (auto &[d, s] : overflow) emit(Op::MOV, d, s);
        }
        // The select will branch anyway. Postpone one private chain
        // of address computations until we know that address is needed.
        // Leave loads (including volatile reads) at their original sites.
        for (Instruction &I : BB) {
            auto *S = dyn_cast<SelectInst>(&I);
            if (!S || !S->getType()->isPointerTy() || S->use_empty() || MF.naked) continue;
            for (Value *V : {S->getTrueValue(), S->getFalseValue()}) {
                auto *P = dyn_cast<Instruction>(V);
                while (P && P->getParent() == &BB && P->hasOneUse() && isa<GetElementPtrInst, AddrSpaceCastInst>(P)) {
                    selectAddresses_[S].push_back(P);
                    omitted_.insert(P);
                    P = dyn_cast<Instruction>(P->getOperand(0));
                }
                if (selectAddresses_.contains(S)) break;
            }
        }
        for (Instruction *ip = &BB.front(); ip;) {
            Instruction &I = *ip;
            ip = I.getNextNode();
            srcInst_ = &I;
            if (auto *L = dyn_cast<LoadInst>(&I); L && C.cpu->xpage && !MF.naked && L->isVolatile()) {
                if (Instruction *after = pagedStream(*L)) {
                    ip = after;
                    continue;
                }
            }
            if (isa<PHINode>(&I) || omitted_.count(&I)) continue;
            select(I);
            if (failed_) return false;
        }
        srcInst_ = nullptr;
    }
    return !failed_;
}

void Selector::select(Instruction &I) {
    if (I.isTerminator()) return selectTerminator(I);
    if (MF.naked && !isa<CallInst>(&I)) {
        fail("naked functions may only contain inline assembly");
        return;
    }
    // Values only used by a fused compare-branch need no register.
    if (auto *Cmp = dyn_cast<ICmpInst>(&I); Cmp && foldableCompare(Cmp)) return;
    // Address arithmetic folded into its loads and stores.
    if (foldedGEP(&I) || zextOnlyForFoldedGEPs(I)) return;
    if (fusedBitLoad(&I)) return;
    if (directRmwPart(I)) return;
    if (I.use_empty() && !I.mayHaveSideEffects()) return;
    switch (I.getOpcode()) {
    case Instruction::Add:
    case Instruction::Sub:
    case Instruction::And:
    case Instruction::Or:
    case Instruction::Xor:
        return selectBinary(cast<BinaryOperator>(I));
    case Instruction::Mul:
        return selectMul(cast<BinaryOperator>(I));
    case Instruction::UDiv:
    case Instruction::URem:
    case Instruction::SDiv:
    case Instruction::SRem:
        return selectDiv(cast<BinaryOperator>(I));
    case Instruction::Shl:
    case Instruction::LShr:
    case Instruction::AShr:
        return selectShift(cast<BinaryOperator>(I));
    case Instruction::ZExt:
    case Instruction::SExt:
    case Instruction::Trunc:
    case Instruction::PtrToInt:
    case Instruction::IntToPtr:
    case Instruction::BitCast:
    case Instruction::AddrSpaceCast:
        return selectCast(cast<CastInst>(I));
    case Instruction::ICmp:
        return selectICmp(cast<ICmpInst>(I));
    case Instruction::Select:
        return selectSelect(cast<SelectInst>(I));
    case Instruction::Load:
        return selectLoad(cast<LoadInst>(I));
    case Instruction::Store:
        return selectStore(cast<StoreInst>(I));
    case Instruction::GetElementPtr:
        return selectGEP(cast<GetElementPtrInst>(I));
    case Instruction::Call:
        return selectCall(cast<CallInst>(I));
    case Instruction::Alloca:
        return; // frame offset, see byteOf
    case Instruction::ExtractValue: {
        auto &EV = cast<ExtractValueInst>(I);
        unsigned off = aggregateElement(DL, EV.getAggregateOperand()->getType(), EV.getIndices()).first;
        for (unsigned i = 0, n = sizeOf(&I); i < n; ++i) copy(dst(&I, i), byteOf(EV.getAggregateOperand(), off + i));
        return;
    }
    case Instruction::InsertValue: {
        auto &IV = cast<InsertValueInst>(I);
        auto [off, ET] = aggregateElement(DL, IV.getType(), IV.getIndices());
        unsigned size = unsigned(DL.getTypeStoreSize(ET).getFixedValue());
        for (unsigned i = 0, n = sizeOf(&I); i < n; ++i)
            copy(dst(&I, i), i >= off && i < off + size ? byteOf(IV.getInsertedValueOperand(), i - off)
                                                        : byteOf(IV.getAggregateOperand(), i));
        return;
    }
    case Instruction::Freeze: {
        unsigned n = sizeOf(&I);
        for (unsigned i = 0; i < n; ++i) copy(dst(&I, i), byteOf(I.getOperand(0), i));
        return;
    }
    default:
        fail(std::string("unsupported instruction: ") + I.getOpcodeName());
    }
}

// Deliberate miscompilation for checking that the execution tests notice:
// MCC51_FAULT=addc drops the carry between bytes of additions.
static bool faultAddc() {
    static const bool on = [] {
        const char *f = getenv("MCC51_FAULT");
        return f && std::string(f) == "addc";
    }();
    return on;
}

void Selector::selectBinary(BinaryOperator &I) {
    unsigned n = sizeOf(&I);
    Value *x = I.getOperand(0), *y = I.getOperand(1);
    unsigned opc = I.getOpcode();
    if (opc == Instruction::Add || opc == Instruction::Sub) {
        bool sub = opc == Instruction::Sub;
        // Leading zero bytes of a constant addend leave those bytes unchanged.
        unsigned i = 0;
        for (; i < n; ++i) {
            Operand yb = byteOf(y, i);
            if (!(yb.kind == Operand::Imm && yb.value == 0)) break;
            copy(dst(&I, i), byteOf(x, i));
        }
        if (sub && i < n) emit(Op::CLR, Operand::reg(CY));
        for (unsigned k = i; k < n; ++k) {
            toA(x, k);
            Op op = sub ? Op::SUBB : (k == i || faultAddc() ? Op::ADD : Op::ADDC);
            emit(op, Operand::reg(A), byteOf(y, k));
            fromA(dst(&I, k));
        }
        return;
    }
    for (unsigned i = 0; i < n; ++i) {
        Operand xb = byteOf(x, i), yb = byteOf(y, i);
        if (xb.kind == Operand::Imm && yb.kind != Operand::Imm) std::swap(xb, yb);
        if (yb.kind == Operand::Imm) {
            int k = yb.value;
            if (opc == Instruction::And && k == 0) { copy(dst(&I, i), Operand::imm(0)); continue; }
            if (opc == Instruction::And && k == 0xff) { copy(dst(&I, i), xb); continue; }
            if (opc != Instruction::And && k == 0) { copy(dst(&I, i), xb); continue; }
            if (opc == Instruction::Or && k == 0xff) { copy(dst(&I, i), Operand::imm(0xff)); continue; }
            if (opc == Instruction::Xor && k == 0xff) {
                movA(xb);
                emit(Op::CPL, Operand::reg(A));
                fromA(dst(&I, i));
                continue;
            }
        }
        movA(xb);
        emit(opc == Instruction::And ? Op::ANL : opc == Instruction::Or ? Op::ORL : Op::XRL, Operand::reg(A), yb);
        fromA(dst(&I, i));
    }
}

void Selector::selectMul(BinaryOperator &I) {
    unsigned n = sizeOf(&I);
    Value *x = I.getOperand(0), *y = I.getOperand(1);
    if (n == 1) {
        toA(x, 0);
        emit(Op::MOV, Operand::reg(B), byteOf(y, 0));
        emit(Op::MUL).defs = bit(A) | bit(B) | bit(CY);
        fromA(dst(&I, 0));
        return;
    }
    if (n == 2) {
        // lo(x*y) = x0*y0 + ((x0*y1 + x1*y0) << 8), leaving out the
        // products with a factor byte known to be zero.
        auto zero = [](const Operand &o) { return o.kind == Operand::Imm && o.value == 0; };
        Operand x0 = byteOf(x, 0), x1 = byteOf(x, 1), y0 = byteOf(y, 0), y1 = byteOf(y, 1);
        std::vector<std::pair<unsigned, Operand>> cross; // x byte, y byte
        if (!zero(x0) && !zero(y1)) cross.push_back({0, y1});
        if (!zero(x1) && !zero(y0)) cross.push_back({1, y0});
        int t = -1; // the high byte so far
        if (!zero(x0) && !zero(y0)) {
            toA(x, 0);
            emit(Op::MOV, Operand::reg(B), y0);
            emit(Op::MUL).defs = bit(A) | bit(B) | bit(CY);
            fromA(dst(&I, 0));
            if (cross.empty()) {
                emit(Op::MOV, dst(&I, 1), Operand::reg(B));
                return;
            }
            t = MF.newVReg();
            emit(Op::MOV, Operand::vreg(t), Operand::reg(B));
        } else {
            copy(dst(&I, 0), Operand::imm(0));
            if (cross.empty()) {
                copy(dst(&I, 1), Operand::imm(0));
                return;
            }
        }
        for (size_t k = 0; k < cross.size(); ++k) {
            toA(x, cross[k].first);
            emit(Op::MOV, Operand::reg(B), cross[k].second);
            emit(Op::MUL).defs = bit(A) | bit(B) | bit(CY);
            if (t >= 0) emit(Op::ADD, Operand::reg(A), Operand::vreg(t));
            if (k + 1 == cross.size()) {
                fromA(dst(&I, 1));
            } else {
                if (t < 0) t = MF.newVReg();
                emit(Op::MOV, Operand::vreg(t), Operand::reg(A));
            }
        }
        return;
    }
    Value *cx = x, *cy = y;
    if (isa<ConstantInt>(cx)) std::swap(cx, cy);
    if (n > 2 && isSparseFactor(cy)) {
        // Sum of shifted copies, one per set bit of the factor.
        APInt k = cast<ConstantInt>(cy)->getValue();
        std::vector<Operand> acc;
        for (unsigned i = 0; i < n; ++i) acc.push_back(Operand::imm(0));
        std::vector<Operand> cur;
        for (unsigned i = 0; i < n; ++i) cur.push_back(byteOf(cx, i));
        unsigned shifted = 0;
        bool first = true;
        for (unsigned b = 0; b < n * 8; ++b) {
            if (!k[b]) continue;
            // cur := x << b, from the previous shift.
            unsigned by = b - shifted;
            shifted = b;
            if (by) {
                std::vector<Operand> next;
                for (unsigned i = 0; i < n; ++i) next.push_back(Operand::vreg(MF.newVReg()));
                unsigned bytes = by / 8, bits = by % 8;
                for (unsigned i = n; i-- > 0;) copy(next[i], i >= bytes ? cur[i - bytes] : Operand::imm(0));
                for (unsigned r = 0; r < bits; ++r)
                    for (unsigned i = bytes; i < n; ++i) {
                        movA(next[i]);
                        if (i == bytes) emit(Op::ADD, Operand::reg(A), Operand::reg(A));
                        else emit(Op::RLC, Operand::reg(A));
                        fromA(next[i]);
                    }
                cur = next;
            }
            if (first) {
                for (unsigned i = 0; i < n; ++i) {
                    acc[i] = Operand::vreg(MF.newVReg());
                    copy(acc[i], cur[i]);
                }
                first = false;
                continue;
            }
            unsigned low = b / 8; // bytes of cur below this are zero
            for (unsigned i = low; i < n; ++i) {
                movA(acc[i]);
                emit(i == low ? Op::ADD : Op::ADDC, Operand::reg(A), cur[i]);
                fromA(acc[i]);
            }
        }
        for (unsigned i = 0; i < n; ++i) copy(dst(&I, i), acc[i]);
        return;
    }
    if (n == 4) {
        // Helper: R7..R4 = R7..R4 * R3..R0
        Inst P(Op::PCOPY);
        for (unsigned i = 0; i < 4; ++i) {
            P.dsts.push_back(Operand::reg(kArgRegs[i]));
            P.srcs.push_back(byteOf(x, i));
            P.dsts.push_back(Operand::reg(kArgRegs[4 + i]));
            P.srcs.push_back(byteOf(y, i));
        }
        P.src = srcInst_;
        MF.blocks[cur_].insts.push_back(std::move(P));
        Inst &call = emit(Op::LCALL, Operand::func(C.helper("__mcc51_mul32")));
        call.uses = kAllR;
        call.defs = kAllPhys;
        Inst R(Op::PCOPY);
        for (unsigned i = 0; i < 4; ++i) {
            R.dsts.push_back(dst(&I, i));
            R.srcs.push_back(Operand::reg(kArgRegs[i]));
        }
        R.src = srcInst_;
        MF.blocks[cur_].insts.push_back(std::move(R));
        return;
    }
    fail("unsupported multiplication width");
}

void Selector::selectDiv(BinaryOperator &I) {
    unsigned n = sizeOf(&I);
    bool rem = I.getOpcode() == Instruction::URem || I.getOpcode() == Instruction::SRem;
    bool isSigned = I.getOpcode() == Instruction::SDiv || I.getOpcode() == Instruction::SRem;
    if (n == 1 && !isSigned) {
        toA(I.getOperand(0), 0);
        emit(Op::MOV, Operand::reg(B), byteOf(I.getOperand(1), 0));
        emit(Op::DIV).defs = bit(A) | bit(B) | bit(CY);
        emit(Op::MOV, dst(&I, 0), Operand::reg(rem ? B : A));
        return;
    }
    if (n == 2 || n == 4) {
        std::string name = std::string("__mcc51_") + (isSigned ? "s" : "u") + (rem ? "rem" : "div") +
                           std::to_string(n * 8);
        Inst P(Op::PCOPY);
        for (unsigned i = 0; i < n; ++i) {
            P.dsts.push_back(Operand::reg(kArgRegs[i]));
            P.srcs.push_back(byteOf(I.getOperand(0), i));
            P.dsts.push_back(Operand::reg(kArgRegs[n + i]));
            P.srcs.push_back(byteOf(I.getOperand(1), i));
        }
        P.src = srcInst_;
        MF.blocks[cur_].insts.push_back(std::move(P));
        Inst &call = emit(Op::LCALL, Operand::func(C.helper(name)));
        call.uses = kAllR;
        call.defs = kAllPhys;
        Inst R(Op::PCOPY);
        for (unsigned i = 0; i < n; ++i) {
            R.dsts.push_back(dst(&I, i));
            R.srcs.push_back(Operand::reg(kArgRegs[i]));
        }
        R.src = srcInst_;
        MF.blocks[cur_].insts.push_back(std::move(R));
        return;
    }
    fail("unsupported division");
}

// Bits of I's result that its users read. Others may hold anything.
APInt Selector::demandedBits(Instruction &I) {
    unsigned w = DL.getTypeSizeInBits(I.getType());
    if (!demanded_) {
        assumptions_ = std::make_unique<AssumptionCache>(F);
        if (!domTree_) domTree_ = std::make_unique<DominatorTree>(F);
        demanded_ = std::make_unique<DemandedBits>(F, *assumptions_, *domTree_);
    }
    APInt d = demanded_->getDemandedBits(&I);
    if (d.getBitWidth() != w) return APInt::getAllOnes(w);
    return d;
}

// Instructions to rotate A by k bits one way round, with swap for four.
static unsigned rotation(unsigned k) { return k >= 4 ? 1 + k - 4 : k; }

// Rotate A by k bits, the shorter way round.
void Selector::rotate(bool left, unsigned k) {
    k %= 8;
    if (rotation(8 - k) < rotation(k)) left = !left, k = 8 - k;
    if (k >= 4) emit(Op::SWAP, Operand::reg(A)), k -= 4;
    for (; k; --k) emit(left ? Op::RL : Op::RR, Operand::reg(A));
}

static bool variableMask(const Instruction &I) {
    return I.getOpcode() == Instruction::Shl && (I.getType()->isIntegerTy(8) || I.getType()->isIntegerTy(16)) &&
           match(I.getOperand(0), PatternMatch::m_One()) && !isa<ConstantInt>(I.getOperand(1));
}

// A byte shift loop takes about 11 bytes, a lookup 6. Five sites
// cover the 24 bytes of CODE even if none needs the high byte.
static bool useMaskTable(Module &M) {
    unsigned count = 0;
    for (auto &F : M)
        for (auto &BB : F)
            for (auto &I : BB)
                if (variableMask(I) && ++count >= 5) return true;
    return false;
}

void Selector::selectShift(BinaryOperator &I) {
    unsigned n = sizeOf(&I);
    Value *x = I.getOperand(0);
    unsigned opc = I.getOpcode();
    std::vector<Operand> d;
    for (unsigned i = 0; i < n; ++i) d.push_back(dst(&I, i));

    auto oneBit = [&](const std::vector<Operand> &v) {
        if (opc == Instruction::Shl) {
            for (unsigned i = 0; i < n; ++i) {
                movA(v[i]);
                if (i == 0) emit(Op::ADD, Operand::reg(A), Operand::reg(A));
                else emit(Op::RLC, Operand::reg(A));
                fromA(v[i]);
            }
        } else {
            if (opc == Instruction::AShr) {
                movA(v[n - 1]);
                emit(Op::MOV, Operand::reg(CY), Operand::bitAddr(0xe7)); // ACC.7
            } else {
                emit(Op::CLR, Operand::reg(CY));
            }
            for (unsigned i = n; i-- > 0;) {
                movA(v[i]);
                emit(Op::RRC, Operand::reg(A));
                fromA(v[i]);
            }
        }
    };

    if (auto *amt = dyn_cast<ConstantInt>(I.getOperand(1))) {
        unsigned s = unsigned(amt->getZExtValue());
        if (s >= n * 8) {
            if (opc == Instruction::AShr) s = n * 8 - 1;
            else {
                for (unsigned i = 0; i < n; ++i) copy(d[i], Operand::imm(0));
                return;
            }
        }
        unsigned bytes = s / 8, bits = s % 8;
        // Bytes of x whose bits the result does not use are taken as zero.
        APInt use(n * 8, 0);
        if (opc != Instruction::AShr) {
            APInt dem = demandedBits(I);
            use = opc == Instruction::Shl ? dem.lshr(s) : dem.shl(s);
        }
        auto src = [&](unsigned i) {
            if (opc != Instruction::AShr && use.extractBits(8, i * 8).isZero()) return Operand::imm(0);
            return byteOf(x, i);
        };
        // Whole-byte moves first.
        Operand sign;
        if (opc == Instruction::AShr && bytes) {
            int t = MF.newVReg();
            toA(x, n - 1);
            emit(Op::RLC, Operand::reg(A));
            emit(Op::SUBB, Operand::reg(A), Operand::reg(A));
            emit(Op::MOV, Operand::vreg(t), Operand::reg(A));
            sign = Operand::vreg(t);
        }
        std::vector<Operand> moved(n);
        if (opc == Instruction::Shl) {
            for (unsigned i = n; i-- > 0;) moved[i] = i >= bytes ? src(i - bytes) : Operand::imm(0);
        } else {
            for (unsigned i = 0; i < n; ++i)
                moved[i] = i + bytes < n ? src(i + bytes) : (opc == Instruction::AShr ? sign : Operand::imm(0));
        }
        for (unsigned i = n; i-- > 0;) copy(d[i], moved[i]);
        if (bits == 0) return;
        if (opc == Instruction::AShr) {
            for (unsigned k = 0; k < bits; ++k) oneBit(d);
            return;
        }
        // Only a window of bytes needs shifting: below it (for shl) or
        // above it (for lshr) the bytes are zero, and the result bytes past
        // its other end are not used.
        bool left = opc == Instruction::Shl;
        APInt dem = demandedBits(I);
        auto zero = [&](unsigned i) { return moved[i].kind == Operand::Imm && moved[i].value == 0; };
        auto used = [&](unsigned i) { return !dem.extractBits(8, i * 8).isZero(); };
        int first = -1, last = -1;
        for (unsigned i = 0; i < n; ++i) {
            if (left ? !zero(i) : used(i)) {
                if (first < 0) first = int(i);
            }
            if (left ? used(i) : !zero(i)) last = int(i);
        }
        if (first < 0 || last < first) return;
        unsigned w = unsigned(last - first + 1);
        // Bit by bit costs about 3 bytes per byte and bit. Rotating every
        // byte and merging neighbours with a mask costs about 6 per byte
        // plus the rotations, whatever the count.
        unsigned rot = std::min(rotation(bits), rotation(8 - bits));
        unsigned stepwise = w == 1 ? 2 + 2 * bits : bits * (3 * w + (left ? 0 : 1));
        unsigned rotated = w == 1 ? 4 + rot : 6 * w + w * rot;
        if (stepwise <= rotated) {
            for (unsigned k = 0; k < bits; ++k) {
                if (!left) emit(Op::CLR, Operand::reg(CY));
                for (unsigned j = 0; j < w; ++j) {
                    unsigned i = left ? unsigned(first) + j : unsigned(last) - j;
                    movA(d[i]);
                    if (left) emit(j == 0 ? Op::ADD : Op::RLC, Operand::reg(A), j == 0 ? Operand::reg(A) : Operand{});
                    else emit(Op::RRC, Operand::reg(A));
                    fromA(d[i]);
                }
            }
            return;
        }
        // Rotate each byte by the count, so that the bits of byte i and the
        // ones it receives from its neighbour sit in place; a mask selects
        // the bits to keep: (r_i & M) | (r_j & ~M) == ((r_i ^ r_j) & M) ^ r_j,
        // with j the neighbour the bits come from (i - 1 for shl, i + 1 for
        // lshr). The byte at the far end keeps only r_i & M.
        int mask = left ? (0xff << bits) & 0xff : 0xff >> bits;
        int step = left ? -1 : 1;                        // towards the neighbour
        int from = left ? last : first, end = left ? first : last;
        for (int i = end; i != from; i -= step) {        // all but the first merged byte
            movA(d[unsigned(i)]);
            rotate(left, bits);
            fromA(d[unsigned(i)]);
        }
        for (int i = from; i != end; i += step) {
            movA(d[unsigned(i)]);
            if (i == from) rotate(left, bits);
            emit(Op::XRL, Operand::reg(A), d[unsigned(i + step)]);
            emit(Op::ANL, Operand::reg(A), Operand::imm(mask));
            emit(Op::XRL, Operand::reg(A), d[unsigned(i + step)]);
            fromA(d[unsigned(i)]);
        }
        movA(d[unsigned(end)]);
        if (w == 1) rotate(left, bits);
        emit(Op::ANL, Operand::reg(A), Operand::imm(mask));
        fromA(d[unsigned(end)]);
        return;
    }
    if (variableMask(I)) {
        if (!C.useMaskTable) C.useMaskTable = useMaskTable(C.M);
        if (*C.useMaskTable) {
            // The two 16-entry tables overlap. At count 8 the high
            // byte starts at 1 just as the low byte becomes zero.
            int table = C.helper("__mcc51_masks");
            APInt used = demandedBits(I);
            for (unsigned i = 0; i < n; ++i) {
                if (byteOf(&I, i).isImm()) continue;
                if (used.extractBits(8, i * 8).isZero()) {
                    copy(d[i], Operand::imm(0));
                    continue;
                }
                emit(Op::MOV, Operand::of(Operand::Dptr), Operand::immSym(table, i ? 0 : 8, 2));
                toA(I.getOperand(1), 0);
                emit(Op::MOVC, Operand::reg(A), Operand::of(Operand::AtADptr));
                fromA(d[i]);
            }
            return;
        }
    }
    // Variable amount: copy, then loop count times.
    for (unsigned i = 0; i < n; ++i) copy(d[i], byteOf(x, i));
    int count = MF.newVReg();
    toA(I.getOperand(1), 0);
    emit(Op::MOV, Operand::vreg(count), Operand::reg(A));
    int loop = newLabel(), done = newLabel();
    branch(Op::JZ, {}, {}, done);
    jump(loop);
    startBlock(loop);
    oneBit(d);
    emit(Op::DJNZ, Operand::vreg(count), Operand::label(loop));
    startBlock(done);
}

// Whether a truncation to i1 can leave its byte as it is: a bool that is
// only branched on. LLVM knows its byte is 0 or 1 (nuw), and the tests look
// for zero. The byte must come whole from memory, a call or an argument;
// other code may leave anything in bits that a truncation does not use.
static bool testedWhole(const TruncInst &I) {
    const Value *x = I.getOperand(0);
    if (!I.hasNoUnsignedWrap() || !(isa<LoadInst>(x) || isa<CallBase>(x) || isa<Argument>(x))) return false;
    return all_of(I.users(), [&](const User *U) {
        if (isa<CondBrInst>(U)) return true;
        auto *S = dyn_cast<SelectInst>(U);
        return S && S->getCondition() == &I && S->getTrueValue() != &I && S->getFalseValue() != &I;
    });
}

// The address of an object or arithmetic inside it, which is never null.
// LLVM knows this for address space 0 only. An __at object may be at 0.
static bool pointsIntoObject(const Value *V) {
    for (;;) {
        if (auto *G = dyn_cast<GEPOperator>(V); G && G->isInBounds()) V = G->getPointerOperand();
        else if (auto *C = dyn_cast<AddrSpaceCastOperator>(V)) V = C->getPointerOperand();
        else break;
    }
    auto *GV = dyn_cast<GlobalVariable>(V);
    return isa<AllocaInst>(V) || (GV && !GV->hasExternalWeakLinkage() && !GV->getMetadata(kMDAt));
}

void Selector::selectCast(CastInst &I) {
    unsigned n = sizeOf(&I);
    Value *x = I.getOperand(0);
    unsigned m = sizeOf(x);
    switch (I.getOpcode()) {
    case Instruction::Trunc:
        if (I.getType()->isIntegerTy(1)) {
            toA(x, 0);
            if (!testedWhole(cast<TruncInst>(I))) emit(Op::ANL, Operand::reg(A), Operand::imm(1));
            fromA(dst(&I, 0));
            return;
        }
        for (unsigned i = 0; i < n; ++i) copy(dst(&I, i), byteOf(x, i));
        return;
    case Instruction::ZExt:
        for (unsigned i = 0; i < n; ++i) copy(dst(&I, i), i < m ? byteOf(x, i) : Operand::imm(0));
        return;
    case Instruction::SExt: {
        // A boolean is one byte holding 0 or 1, so even byte 0 changes.
        if (x->getType()->isIntegerTy(1)) {
            emit(Op::CLR, Operand::reg(CY));
            emit(Op::CLR, Operand::reg(A));
            emit(Op::SUBB, Operand::reg(A), byteOf(x, 0));
            for (unsigned i = 0; i < n; ++i) fromA(dst(&I, i));
            return;
        }
        for (unsigned i = 0; i < m; ++i) copy(dst(&I, i), byteOf(x, i));
        if (n == m) return;
        toA(x, m - 1);
        emit(Op::RLC, Operand::reg(A));
        emit(Op::SUBB, Operand::reg(A), Operand::reg(A));
        for (unsigned i = m; i < n; ++i) fromA(dst(&I, i));
        return;
    }
    case Instruction::AddrSpaceCast: {
        unsigned from = x->getType()->getPointerAddressSpace(), to = I.getType()->getPointerAddressSpace();
        copy(dst(&I, 0), byteOf(x, 0));
        int adjust = 0;
        if (from == AS_XDATA && to == AS_GENERIC) adjust = 0xc0;
        else if (from == AS_GENERIC && to == AS_XDATA) adjust = 0x40;
        else if ((from == AS_CODE && to == AS_GENERIC) || (from == AS_GENERIC && to == AS_CODE)) adjust = 0;
        else if (from != to) {
            fail(std::string("unsupported address space conversion from ") + addrSpaceName(from) + " to " +
                 addrSpaceName(to));
            return;
        }
        if (adjust == 0) {
            copy(dst(&I, 1), byteOf(x, 1));
        } else if (pointsIntoObject(x) || isKnownNonZero(x, SimplifyQuery(DL, &I))) {
            toA(x, 1);
            emit(Op::ADD, Operand::reg(A), Operand::imm(adjust));
            fromA(dst(&I, 1));
        } else {
            // A null pointer converts to a null pointer (C11 6.3.2.3p4), and
            // LLVM assumes so too. Zero takes the branch with A = 0.
            int done = newLabel();
            toA(x, 0);
            emit(Op::ORL, Operand::reg(A), byteOf(x, 1));
            branch(Op::JZ, {}, {}, done);
            toA(x, 1);
            emit(Op::ADD, Operand::reg(A), Operand::imm(adjust));
            startBlock(done);
            fromA(dst(&I, 1));
        }
        return;
    }
    default: // ptrtoint, inttoptr, bitcast
        for (unsigned i = 0; i < n; ++i) copy(dst(&I, i), i < m ? byteOf(x, i) : Operand::imm(0));
        return;
    }
}

bool Selector::foldedGEP(const Value *V, FoldedGEP *out) {
    auto *G = dyn_cast<GetElementPtrInst>(V);
    if (!G) return false;
    auto *K = dyn_cast<Constant>(G->getPointerOperand());
    PtrConst pc;
    if (!K || !ptrConst(K, pc) || pc.sym < 0 || !pc.gv) return false;
    const GlobalPlace &place = C.globals.at(pc.gv);
    if (place.kind != GlobalPlace::Xram && place.kind != GlobalPlace::Code) return false;
    // base + constant + index * stride, with exactly one variable index
    APInt off(16, 0);
    unsigned stride = 1;
    const Value *index = nullptr;
    Type *ty = G->getSourceElementType();
    unsigned k = 0;
    for (auto it = G->idx_begin(); it != G->idx_end(); ++it, ++k) {
        uint64_t scale;
        if (k == 0) {
            scale = DL.getTypeAllocSize(ty).getFixedValue();
        } else if (auto *ST = dyn_cast<StructType>(ty)) {
            unsigned field = unsigned(cast<ConstantInt>(*it)->getZExtValue());
            off += APInt(16, DL.getStructLayout(ST)->getElementOffset(field).getFixedValue());
            ty = ST->getElementType(field);
            continue;
        } else {
            ty = ty->isArrayTy() ? ty->getArrayElementType() : ty;
            scale = DL.getTypeAllocSize(ty).getFixedValue();
        }
        if (auto *CI = dyn_cast<ConstantInt>(*it)) {
            off += APInt(16, uint64_t(CI->getSExtValue() * int64_t(scale)), false, /*implicitTrunc=*/true);
            continue;
        }
        if (index || !(*it)->getType()->isIntegerTy(16)) return false;
        if (scale != 1) {
            auto *z = dyn_cast<ZExtInst>(*it);
            if (place.kind != GlobalPlace::Code || !z || !z->getSrcTy()->isIntegerTy(8) || scale < 2 || scale > 255)
                return false;
            stride = unsigned(scale);
        }
        index = *it;
    }
    if (!index) return false;
    for (const User *U : G->users()) {
        if (stride != 1 && (!isa<LoadInst>(U) || !U->getType()->isIntegerTy(8))) return false;
        if (auto *L = dyn_cast<LoadInst>(U); L && L->getPointerOperand() == G) continue;
        if (auto *S = dyn_cast<StoreInst>(U); S && S->getPointerOperand() == G && S->getValueOperand() != G) continue;
        return false;
    }
    if (out) {
        out->base = pc;
        out->stride = stride;
        out->base.offset += off.getSExtValue();
        out->zext = nullptr;
        out->index = index;
        if (auto *Z = dyn_cast<ZExtInst>(index); Z && Z->getSrcTy()->isIntegerTy(8)) {
            out->index = Z->getOperand(0);
            out->zext = Z;
        }
    }
    return true;
}

// A zero extension that only feeds folded GEPs, which read its source.
bool Selector::zextOnlyForFoldedGEPs(const Instruction &I) {
    auto *Z = dyn_cast<ZExtInst>(&I);
    if (!Z || !Z->getSrcTy()->isIntegerTy(8) || !Z->getDestTy()->isIntegerTy(16) || Z->use_empty()) return false;
    for (const User *U : Z->users())
        if (!foldedGEP(U)) return false;
    return true;
}

bool Selector::foldableCompare(const Value *cond) const {
    auto *Cmp = dyn_cast<ICmpInst>(cond);
    if (!Cmp || !Cmp->hasOneUse()) return false;
    auto *U = cast<Instruction>(*Cmp->user_begin());
    if (U->getParent() != Cmp->getParent()) return false;
    if (isa<CondBrInst>(U)) return true;
    if (auto *Sel = dyn_cast<SelectInst>(U)) return Sel->getCondition() == Cmp;
    return false;
}

// A byte AND, OR or XOR of a direct byte, stored back to the same byte,
// becomes one anl, orl or xrl on it. That is still one read and one write,
// and neither an interrupt nor the hardware can come between them: a flag
// cleared by writing 0, set by the hardware after a separate read, would be
// cleared again by the write.
bool Selector::directRmw(const StoreInst *S, const LoadInst **Lout, const BinaryOperator **Bout) {
    if (MF.naked || S->isAtomic() || !S->getValueOperand()->getType()->isIntegerTy(8)) return false;
    auto *B = dyn_cast<BinaryOperator>(S->getValueOperand());
    if (!B || !B->hasOneUse() || B->getParent() != S->getParent()) return false;
    unsigned opc = B->getOpcode();
    if (opc != Instruction::And && opc != Instruction::Or && opc != Instruction::Xor) return false;
    const LoadInst *L = nullptr;
    for (unsigned k = 0; k < 2 && !L; ++k)
        if (auto *X = dyn_cast<LoadInst>(B->getOperand(k)); X && X->getPointerOperand() == S->getPointerOperand())
            L = X;
    if (!L || L->isAtomic() || !L->hasOneUse() || L->getParent() != S->getParent()) return false;
    auto *K = dyn_cast<Constant>(S->getPointerOperand());
    PtrConst pc;
    if (!K || !ptrConst(K, pc)) return false;
    if (pc.sym >= 0) {
        if (!pc.gv) return false;
        auto kind = C.globals.at(pc.gv).kind;
        if (kind != GlobalPlace::Sfr && kind != GlobalPlace::Data) return false;
    } else if (S->getPointerAddressSpace() != AS_SFR && S->getPointerAddressSpace() != AS_DATA) {
        return false;
    }
    // The byte is read at the store instead: nothing in between may touch memory.
    for (auto it = std::next(L->getIterator()); &*it != S; ++it)
        if (it->mayReadOrWriteMemory()) return false;
    if (Lout) *Lout = L;
    if (Bout) *Bout = B;
    return true;
}

bool Selector::directRmwPart(const Instruction &I) {
    const Instruction *U = &I;
    if (isa<LoadInst>(U)) {
        if (!U->hasOneUse()) return false;
        U = cast<Instruction>(*U->user_begin());
    }
    if (!isa<BinaryOperator>(U) || !U->hasOneUse()) return false;
    auto *S = dyn_cast<StoreInst>(*U->user_begin());
    const LoadInst *L;
    const BinaryOperator *B;
    return S && S->getValueOperand() == U && directRmw(S, &L, &B) && (&I == L || &I == B);
}

bool Selector::fusedBitLoad(const Value *V, Operand *bit) {
    auto *L = dyn_cast<LoadInst>(V);
    if (!L || !L->getType()->isIntegerTy(1) || !L->hasOneUse()) return false;
    auto *K = dyn_cast<Constant>(L->getPointerOperand());
    PtrConst pc;
    if (!K || !ptrConst(K, pc) || pc.sym < 0 || !pc.gv || C.globals.at(pc.gv).kind != GlobalPlace::Bit) return false;
    auto *U = cast<Instruction>(*L->user_begin());
    if (U->getParent() != L->getParent()) return false;
    if (!isa<CondBrInst>(U))
        if (auto *Sel = dyn_cast<SelectInst>(U); !(Sel && Sel->getCondition() == L)) return false;
    // The bit is read at the test instead: nothing in between may touch memory.
    for (auto it = std::next(L->getIterator()); &*it != U; ++it)
        if (it->mayReadOrWriteMemory()) return false;
    if (bit) *bit = Operand{Operand::BitSym, 0, 0, pc.sym, int(pc.offset)};
    return true;
}

static bool isZero(const Operand &b) { return b.kind == Operand::Imm && b.value == 0; }

// SUBB borrows for x < y, or x <= y with an initial borrow of one.
// Changes A, and B when both are signed variables.
void Selector::subtractCompare(Value *x, Value *y, bool isSigned, bool inclusive) {
    unsigned n = std::max(sizeOf(x), sizeOf(y));
    if (auto *K = dyn_cast<Constant>(y); K && K->isNullValue() && isSigned && !inclusive) {
        toA(x, n - 1);
        emit(Op::RLC, Operand::reg(A));
        return;
    }
    emit(inclusive ? Op::SETB : Op::CLR, Operand::reg(CY));
    for (unsigned i = 0; i < n; ++i) {
        bool top = isSigned && i == n - 1;
        Operand yb = byteOf(y, i);
        // 0 - 0 - borrow leaves the borrow as it is.
        if (!top && isZero(yb) && isZero(byteOf(x, i))) continue;
        if (top) {
            if (yb.kind == Operand::Imm) {
                yb = Operand::imm(yb.value ^ 0x80);
            } else {
                movA(yb);
                emit(Op::XRL, Operand::reg(A), Operand::imm(0x80));
                emit(Op::MOV, Operand::reg(B), Operand::reg(A));
                yb = Operand::reg(B);
            }
        }
        toA(x, i);
        if (top) emit(Op::XRL, Operand::reg(A), Operand::imm(0x80));
        emit(Op::SUBB, Operand::reg(A), yb);
    }
}

// x < y with a constant on one side, as an addition whose carry gives the
// answer: x < K is no carry from x + (2^n - K), and K < y is a carry from
// y + (2^n - 1 - K). It needs no clr c and skips low zero bytes of the
// addend. Returns whether the carry is the inverse of x < y, or nothing if
// neither form applies. Changes A.
std::optional<bool> Selector::addCompare(Value *x, Value *y, bool isSigned) {
    auto *KX = dyn_cast<ConstantInt>(x), *KY = dyn_cast<ConstantInt>(y);
    if (!KX == !KY) return std::nullopt;
    Value *v = KY ? x : y;
    unsigned n = sizeOf(v);
    APInt k = (KY ? KY : KX)->getValue();
    if (k.getBitWidth() != n * 8) return std::nullopt;
    if (isSigned) k ^= APInt::getSignMask(n * 8); // compare with the sign bits flipped
    APInt addend = KY ? -k : ~k;
    if (addend.isZero()) return std::nullopt; // always false
    bool first = true;
    for (unsigned i = 0; i < n; ++i) {
        int b = int(addend.extractBitsAsZExtValue(8, i * 8));
        if (first && b == 0) continue; // no carry out
        toA(v, i);
        if (isSigned && i == n - 1) emit(Op::XRL, Operand::reg(A), Operand::imm(0x80));
        emit(first ? Op::ADD : Op::ADDC, Operand::reg(A), Operand::imm(b));
        first = false;
    }
    return KY != nullptr;
}

// x > -1 as x >= 0 and x <= -1 as x < 0: tests of the sign bit.
static void preferZero(CmpInst::Predicate &pred, Value *&y) {
    if (!match(y, PatternMatch::m_AllOnes())) return;
    if (pred == CmpInst::ICMP_SGT) pred = CmpInst::ICMP_SGE;
    else if (pred == CmpInst::ICMP_SLE) pred = CmpInst::ICMP_SLT;
    else return;
    y = Constant::getNullValue(y->getType());
}

void Selector::compareBranch(CmpInst::Predicate pred, Value *x, Value *y, int T, int Fl, int next) {
    preferZero(pred, y);
    unsigned n = std::max(sizeOf(x), sizeOf(y));
    if (pred == CmpInst::ICMP_EQ || pred == CmpInst::ICMP_NE) {
        int eq = pred == CmpInst::ICMP_EQ ? T : Fl, ne = pred == CmpInst::ICMP_EQ ? Fl : T;
        bool zero = true;
        for (unsigned i = 0; i < n; ++i) {
            Operand yb = byteOf(y, i);
            if (!isZero(yb)) zero = false;
        }
        if (zero) {
            toA(x, 0);
            for (unsigned i = 1; i < n; ++i)
                if (Operand b = byteOf(x, i); !isZero(b)) emit(Op::ORL, Operand::reg(A), b);
            if (next == eq) branch(Op::JNZ, {}, {}, ne);
            else {
                branch(Op::JZ, {}, {}, eq);
                if (next != ne) jump(ne);
            }
            return;
        }
        for (unsigned i = 0; i < n; ++i) {
            Operand xb = byteOf(x, i), yb = byteOf(y, i);
            if (xb.kind == Operand::Imm && yb.kind != Operand::Imm) std::swap(xb, yb);
            movA(xb);
            if (yb.kind == Operand::Imm && yb.value == 0) branch(Op::JNZ, {}, {}, ne);
            else branch(Op::CJNE, Operand::reg(A), yb, ne);
        }
        if (next != eq) jump(eq);
        return;
    }
    bool isSigned = CmpInst::isSigned(pred);
    // Normalise to x < y (carry set) or x >= y (carry clear).
    bool swap = false, wantCarry = true;
    switch (pred) {
    case CmpInst::ICMP_ULT: case CmpInst::ICMP_SLT: break;
    case CmpInst::ICMP_UGE: case CmpInst::ICMP_SGE: wantCarry = false; break;
    case CmpInst::ICMP_UGT: case CmpInst::ICMP_SGT: swap = true; break;
    case CmpInst::ICMP_ULE: case CmpInst::ICMP_SLE: swap = true; wantCarry = false; break;
    default: break;
    }
    if (swap) std::swap(x, y);
    bool signTest = isSigned && match(y, PatternMatch::m_Zero());
    // If y is still in A, test y <= x instead of x < y. The ordinary
    // accumulator and dead copy passes can then drop the round trip.
    const Inst &last = MF.blocks[cur_].insts.back();
    bool reverse = !isSigned && n == 1 && last.op == Op::MOV && last.b.isReg(A) && last.a == byteOf(y, 0);
    if (auto inverted = signTest ? std::nullopt : addCompare(x, y, isSigned)) wantCarry ^= *inverted;
    else if (reverse) {
        subtractCompare(y, x, false, true);
        wantCarry = !wantCarry;
    } else subtractCompare(x, y, isSigned);
    int onCarry = wantCarry ? T : Fl, onNoCarry = wantCarry ? Fl : T;
    if (next == onNoCarry) branch(Op::JC, {}, {}, onCarry);
    else {
        branch(Op::JNC, {}, {}, onNoCarry);
        if (next != onCarry) jump(onCarry);
    }
}

void Selector::condBranch(Value *cond, int T, int Fl, int next) {
    if (auto *Cmp = dyn_cast<ICmpInst>(cond); Cmp && foldableCompare(Cmp))
        return compareBranch(Cmp->getPredicate(), Cmp->getOperand(0), Cmp->getOperand(1), T, Fl, next);
    if (auto *CI = dyn_cast<ConstantInt>(cond)) {
        int target = CI->isZero() ? Fl : T;
        if (target != next) jump(target);
        return;
    }
    if (Operand bit; fusedBitLoad(cond, &bit)) {
        if (next == Fl) branch(Op::JB, bit, {}, T);
        else {
            branch(Op::JNB, bit, {}, Fl);
            if (next != T) jump(T);
        }
        return;
    }
    toA(cond, 0);
    if (next == Fl) branch(Op::JNZ, {}, {}, T);
    else {
        branch(Op::JZ, {}, {}, Fl);
        if (next != T) jump(T);
    }
}

void Selector::selectICmp(ICmpInst &I) {
    // Materialize 0/1.
    Value *x = I.getOperand(0), *y = I.getOperand(1);
    CmpInst::Predicate pred = I.getPredicate();
    preferZero(pred, y);
    unsigned n = std::max(sizeOf(x), sizeOf(y));
    if (pred == CmpInst::ICMP_EQ || pred == CmpInst::ICMP_NE) {
        // A := OR of byte differences; carry := A != 0.
        int t = -1;
        std::vector<unsigned> bytes;
        for (unsigned i = 0; i < n; ++i)
            if (!isZero(byteOf(x, i)) || !isZero(byteOf(y, i))) bytes.push_back(i);
        if (bytes.empty()) bytes.push_back(0);
        for (unsigned i : bytes) {
            toA(x, i);
            Operand yb = byteOf(y, i);
            if (!isZero(yb)) emit(Op::XRL, Operand::reg(A), yb);
            if (i != bytes.front()) emit(Op::ORL, Operand::reg(A), Operand::vreg(t));
            if (i != bytes.back()) {
                if (t < 0) t = MF.newVReg();
                emit(Op::MOV, Operand::vreg(t), Operand::reg(A));
            }
        }
        emit(Op::ADD, Operand::reg(A), Operand::imm(0xff));
        if (pred == CmpInst::ICMP_EQ) emit(Op::CPL, Operand::reg(CY));
    } else {
        bool swap = false, invert = false;
        switch (pred) {
        case CmpInst::ICMP_UGE: case CmpInst::ICMP_SGE: invert = true; break;
        case CmpInst::ICMP_UGT: case CmpInst::ICMP_SGT: swap = true; break;
        case CmpInst::ICMP_ULE: case CmpInst::ICMP_SLE: swap = true; invert = true; break;
        default: break;
        }
        if (swap) std::swap(x, y);
        // An inclusive comparison saves CPL C. Keep constants on the
        // right for immediate subtraction and the signed zero test.
        bool inclusive = invert && !isa<Constant>(y);
        if (inclusive) std::swap(x, y);
        subtractCompare(x, y, CmpInst::isSigned(pred), inclusive);
        if (invert && !inclusive) emit(Op::CPL, Operand::reg(CY));
    }
    emit(Op::CLR, Operand::reg(A));
    emit(Op::RLC, Operand::reg(A));
    fromA(dst(&I, 0));
}

void Selector::selectSelect(SelectInst &I) {
    unsigned n = sizeOf(&I);
    Value *t = I.getTrueValue(), *f = I.getFalseValue();
    std::vector<int> d = regs(&I);
    auto chain = selectAddresses_.find(&I);
    bool invert = chain != selectAddresses_.end() && chain->second.front() == f;
    if (invert) std::swap(t, f);
    // The destination is written on both paths; source vregs stay intact.
    for (unsigned i = 0; i < n; ++i) copy(Operand::vreg(d[i]), byteOf(f, i));
    int Lt = newLabel(), Ldone = newLabel();
    condBranch(I.getCondition(), invert ? Ldone : Lt, invert ? Lt : Ldone, Lt);
    startBlock(Lt);
    if (chain != selectAddresses_.end()) {
        for (Instruction *P : llvm::reverse(chain->second)) {
            srcInst_ = P;
            select(*P);
        }
        srcInst_ = &I;
    }
    for (unsigned i = 0; i < n; ++i) copy(Operand::vreg(d[i]), byteOf(t, i));
    startBlock(Ldone);
}

Addr Selector::address(Value *ptr, unsigned as) {
    Addr a{};
    PtrConst pc;
    auto *K = dyn_cast<Constant>(ptr);
    if (K && ptrConst(K, pc) && pc.sym >= 0 && pc.gv) {
        const GlobalPlace &place = C.globals.at(pc.gv);
        Operand symOp = Operand::immSym(pc.sym, int(pc.offset), 2);
        switch (place.kind) {
        case GlobalPlace::Sfr:
        case GlobalPlace::Data:
            a.mode = Addr::Direct;
            a.base = Operand::symDir(pc.sym, int(pc.offset));
            return a;
        case GlobalPlace::Bit:
            a.mode = Addr::Bit;
            a.base = Operand{Operand::BitSym, 0, 0, pc.sym, int(pc.offset)};
            return a;
        case GlobalPlace::Xram:
            a.mode = Addr::XramConst;
            a.base = symOp;
            if (!place.frame && pc.offset >= 0 && pc.offset < place.size) {
                unsigned off = unsigned(pc.offset);
                a.pageRoom = std::min(place.size - off, 256u - ((place.addr + off) & 255));
            }
            return a;
        case GlobalPlace::Code: a.mode = Addr::CodeConst; a.base = symOp; return a;
        case GlobalPlace::Idata: a.mode = Addr::IdataConst; a.base = Operand::immSym(pc.sym, int(pc.offset), 0); return a;
        }
    }
    if (K && ptrConst(K, pc) && pc.sym < 0) {
        // A constant address in a specific space.
        int addr = int(pc.offset);
        switch (as) {
        case AS_XDATA: a.mode = Addr::XramConst; a.base = Operand::imm16(addr); return a;
        case AS_CODE: a.mode = Addr::CodeConst; a.base = Operand::imm16(addr); return a;
        case AS_DATA:
        case AS_SFR: a.mode = Addr::Direct; a.base = Operand::dir(addr); return a;
        case AS_IDATA: a.mode = Addr::IdataConst; a.base = Operand::imm(addr); return a;
        case AS_GENERIC:
            if (addr >= 1 && addr < kGenericCodeEnd) { a.mode = Addr::CodeConst; a.base = Operand::imm16(addr); return a; }
            if (addr > kGenericXdataBase && addr < kGenericXdataEnd) {
                a.mode = Addr::XramConst;
                a.base = Operand::imm16(addr - kGenericXdataBase);
                return a;
            }
            fail("constant generic pointer outside the CODE and XDATA windows");
            return a;
        default: break;
        }
    }
    if (FoldedGEP fg; foldedGEP(ptr, &fg)) {
        const GlobalPlace &place = C.globals.at(fg.base.gv);
        a.mode = place.kind == GlobalPlace::Code ? Addr::CodePtr : Addr::XramPtr;
        a.symIndex = true;
        a.base = Operand::immSym(fg.base.sym, int(fg.base.offset), 0);
        if (place.onePage()) a.pageSym = fg.base.sym;
        a.lo = byteOf(fg.index, 0);
        a.hi = fg.zext ? Operand::imm(0) : byteOf(fg.index, 1);
        if (fg.zext) {
            a.byteIndex = true;
            a.table = Operand::immSym(fg.base.sym, int(fg.base.offset), 2);
            if (fg.stride != 1) {
                a.tableStride = fg.stride;
                // A zext marked nneg also promises bit 7 is clear.
                a.carryPage = !(fg.stride == 2 && fg.zext->hasNonNeg()) &&
                              computeKnownBits(fg.index, DL).getMaxValue().getZExtValue() * fg.stride > 255;
            }
        } else if (place.size > 1 && place.size <= 256) {
            // An access stays inside its object, so the offset from the
            // start is a byte whatever the index and the constant are.
            a.byteIndex = true;
            a.table = Operand::immSym(fg.base.sym, 0, 2);
            a.tableOffset = int(fg.base.offset) & 0xff;
        }
        return a;
    }
    if (auto *AI = dyn_cast<AllocaInst>(ptr)) {
        a.mode = Addr::XramConst;
        a.base = Operand::immSym(xframeSym_, int(allocaOffset_.at(AI)), 2);
        return a;
    }
    a.lo = byteOf(ptr, 0);
    a.hi = byteOf(ptr, 1);
    switch (as) {
    case AS_XDATA: a.mode = Addr::XramPtr; return a;
    case AS_CODE: a.mode = Addr::CodePtr; return a;
    case AS_IDATA:
    case AS_DATA: a.mode = Addr::IdataPtr; return a;
    case AS_GENERIC: {
        // Use the underlying objects' space when every one is known.
        SmallVector<const Value *, 4> objs;
        getUnderlyingObjects(ptr, objs);
        int space = -1;
        for (const Value *O : objs) {
            int s = -2;
            if (isa<AllocaInst>(O)) s = GlobalPlace::Xram;
            else if (auto *GV = dyn_cast<GlobalVariable>(O)) {
                auto it = C.globals.find(GV);
                if (it != C.globals.end() && !it->second.absolute) s = it->second.kind;
            }
            if (s == -2 || (space != -1 && space != s)) { space = -2; break; }
            space = s;
        }
        if (space == GlobalPlace::Xram) { a.mode = Addr::XramPtr; a.genericXram = true; return a; }
        if (space == GlobalPlace::Code) { a.mode = Addr::CodePtr; return a; }
        a.mode = Addr::GenericPtr;
        return a;
    }
    default:
        fail(std::string("cannot access ") + addrSpaceName(as) + " through a pointer");
        return a;
    }
}

void Selector::setDptr(Addr &a) {
    if (a.mode == Addr::XramConst || a.mode == Addr::CodeConst) {
        emit(Op::MOV, Operand::of(Operand::Dptr), a.base);
        return;
    }
    if (a.symIndex) {
        Operand lo = a.base, hi = a.base;
        hi.part = 1; // high byte of the symbol
        movA(a.lo);
        emit(Op::ADD, Operand::reg(A), lo);
        emit(Op::MOV, Operand::reg(DPL), Operand::reg(A));
        if (a.pageSym >= 0) {
            // An access stays inside its object, and so in its page.
            emit(Op::MOV, Operand::reg(DPH), Operand::immSym(a.pageSym, 0, 1));
            return;
        }
        if (a.hi.kind == Operand::Imm && a.hi.value == 0) emit(Op::CLR, Operand::reg(A));
        else movA(a.hi);
        emit(Op::ADDC, Operand::reg(A), hi);
        emit(Op::MOV, Operand::reg(DPH), Operand::reg(A));
        return;
    }
    emit(Op::MOV, Operand::reg(DPL), a.lo);
    if (a.genericXram) {
        movA(a.hi);
        emit(Op::ADD, Operand::reg(A), Operand::imm(0x40));
        emit(Op::MOV, Operand::reg(DPH), Operand::reg(A));
    } else {
        emit(Op::MOV, Operand::reg(DPH), a.hi);
    }
}

void Selector::loadBytes(Addr &a, const std::vector<Operand> &out, bool) {
    unsigned n = unsigned(out.size());
    switch (a.mode) {
    case Addr::Direct:
        // Registers and frame slots take a direct operand without A.
        for (unsigned i = 0; i < n; ++i) {
            Operand src = a.base;
            src.offset += int(i);
            if (src.kind == Operand::Dir) src.value += int(i);
            if (out[i].isVReg()) {
                emit(Op::MOV, out[i], src);
            } else {
                emit(Op::MOV, Operand::reg(A), src);
                fromA(out[i]);
            }
        }
        return;
    case Addr::Bit:
        emit(Op::MOV, Operand::reg(CY), a.base);
        emit(Op::CLR, Operand::reg(A));
        emit(Op::RLC, Operand::reg(A));
        fromA(out[0]);
        return;
    case Addr::XramConst:
    case Addr::XramPtr:
        setDptr(a);
        for (unsigned i = 0; i < n; ++i) {
            if (i) emit(Op::INC, Operand::of(Operand::Dptr));
            emit(Op::MOVX, Operand::reg(A), Operand::of(Operand::IndDptr));
            fromA(out[i]);
        }
        return;
    case Addr::CodeConst:
    case Addr::CodePtr:
        if (n == 1 && a.byteIndex) {
            emit(Op::MOV, Operand::of(Operand::Dptr), a.table);
            movA(a.lo);
            if (a.tableStride == 2 && !a.carryPage) {
                emit(Op::RL, Operand::reg(A));
            } else if (a.tableStride == 2) {
                emit(Op::ADD, Operand::reg(A), Operand::reg(A));
                int done = newLabel();
                branch(Op::JNC, {}, {}, done);
                emit(Op::INC, Operand::reg(DPH));
                startBlock(done);
            } else if (a.tableStride > 2) {
                emit(Op::MOV, Operand::reg(B), Operand::imm(int(a.tableStride)));
                emit(Op::MUL).defs = bit(A) | bit(B) | bit(CY);
                if (a.carryPage) {
                    // Add B to DPH while keeping the low product for MOVC.
                    emit(Op::XCH, Operand::reg(A), Operand::reg(DPH));
                    emit(Op::ADD, Operand::reg(A), Operand::reg(B));
                    emit(Op::XCH, Operand::reg(A), Operand::reg(DPH));
                }
            }
            if (a.tableOffset) emit(Op::ADD, Operand::reg(A), Operand::imm(a.tableOffset));
            emit(Op::MOVC, Operand::reg(A), Operand::of(Operand::AtADptr));
            fromA(out[0]);
            return;
        }
        setDptr(a);
        for (unsigned i = 0; i < n; ++i) {
            if (n > 1) emit(Op::MOV, Operand::reg(A), Operand::imm(int(i)));
            else emit(Op::CLR, Operand::reg(A));
            emit(Op::MOVC, Operand::reg(A), Operand::of(Operand::AtADptr));
            fromA(out[i]);
        }
        return;
    case Addr::IdataConst:
    case Addr::IdataPtr: {
        Inst &m = emit(Op::MOV, Operand::reg(R0), a.mode == Addr::IdataConst ? a.base : a.lo);
        m.defs = bit(R0);
        for (unsigned i = 0; i < n; ++i) {
            if (i) emit(Op::INC, Operand::reg(R0));
            emit(Op::MOV, Operand::reg(A), Operand::of(Operand::IndR0)).uses = bit(R0);
            fromA(out[i]);
        }
        return;
    }
    case Addr::GenericPtr: {
        int get = C.helper("__mcc51_gget");
        setDptr(a);
        for (unsigned i = 0; i < n; ++i) {
            if (i) emit(Op::INC, Operand::of(Operand::Dptr));
            Inst &call = emit(Op::LCALL, Operand::func(get));
            call.uses = bit(DPL) | bit(DPH);
            call.defs = bit(A) | bit(CY);
            fromA(out[i]);
        }
        return;
    }
    }
}

void Selector::storeBytes(Addr &a, const std::vector<Operand> &in, bool) {
    unsigned n = unsigned(in.size());
    switch (a.mode) {
    case Addr::Direct:
        for (unsigned i = 0; i < n; ++i) {
            Operand d = a.base;
            d.offset += int(i);
            if (d.kind == Operand::Dir) d.value += int(i);
            if (in[i].kind == Operand::Imm || in[i].kind == Operand::ImmSym || in[i].isVReg()) {
                emit(Op::MOV, d, in[i]);
            } else {
                movA(in[i]);
                emit(Op::MOV, d, Operand::reg(A));
            }
        }
        return;
    case Addr::Bit:
        if (in[0].kind == Operand::Imm) {
            emit(in[0].value & 1 ? Op::SETB : Op::CLR, a.base);
        } else {
            movA(in[0]);
            emit(Op::RRC, Operand::reg(A));
            emit(Op::MOV, a.base, Operand::reg(CY));
        }
        return;
    case Addr::XramConst:
    case Addr::XramPtr: {
        // Read sources that are not plain values before DPTR is set up.
        setDptr(a);
        for (unsigned i = 0; i < n; ++i) {
            if (i) emit(Op::INC, Operand::of(Operand::Dptr));
            if (in[i].kind == Operand::Imm && in[i].value == 0) emit(Op::CLR, Operand::reg(A));
            else movA(in[i]);
            emit(Op::MOVX, Operand::of(Operand::IndDptr), Operand::reg(A));
        }
        return;
    }
    case Addr::IdataConst:
    case Addr::IdataPtr: {
        Inst &m = emit(Op::MOV, Operand::reg(R0), a.mode == Addr::IdataConst ? a.base : a.lo);
        m.defs = bit(R0);
        for (unsigned i = 0; i < n; ++i) {
            if (i) emit(Op::INC, Operand::reg(R0));
            movA(in[i]);
            emit(Op::MOV, Operand::of(Operand::IndR0), Operand::reg(A)).uses = bit(R0);
        }
        return;
    }
    case Addr::GenericPtr: {
        int put = C.helper("__mcc51_gput");
        setDptr(a);
        for (unsigned i = 0; i < n; ++i) {
            if (i) emit(Op::INC, Operand::of(Operand::Dptr));
            movA(in[i]);
            Inst &call = emit(Op::LCALL, Operand::func(put));
            call.uses = bit(DPL) | bit(DPH) | bit(A);
            call.defs = bit(A) | bit(B) | bit(CY);
        }
        return;
    }
    case Addr::CodeConst:
    case Addr::CodePtr:
        fail("store to __code memory");
        return;
    }
}

// An unrolled stream of volatile byte accesses to a peripheral register
// array. DPTR walks the source (even across a page boundary); @Ri walks
// the destination. A paired constant store may precede each data store.
// Match a straight-line prefix only. Every consumed SSA result must be
// private to it. Keep the order even when source and destination overlap.
Instruction *Selector::pagedStream(LoadInst &first) {
    auto output = [&](StoreInst *S) -> int {
        if (!S || !S->isVolatile() || S->isAtomic() || S->getPointerAddressSpace() != AS_XDATA ||
            !S->getValueOperand()->getType()->isIntegerTy(8))
            return -1;
        auto *K = dyn_cast<Constant>(S->getPointerOperand());
        PtrConst p;
        if (!K || !ptrConst(K, p) || p.fn) return -1;
        if (p.gv) {
            const auto &place = C.globals.at(p.gv);
            if (!place.absolute || place.kind != GlobalPlace::Xram) return -1;
            p.offset += place.addr;
        }
        // Stay in the SH68F90 peripheral window. Compare subsequent
        // addresses at full width so an 8-bit pointer never wraps mid-run.
        return p.offset >= 0xff80 && p.offset <= 0xffff ? int(p.offset) : -1;
    };

    Value *base = first.getPointerOperand();
    Instruction *next = &first;
    unsigned n = 0;
    int dst = -1, prefix = -1, fill = -1, bias = 0;
    for (; n < 128; ++n) {
        Instruction *I = next;
        // A variable base normally gets one GEP per load. With a fixed
        // source address the GEP may instead be a constant expression.
        auto *G = dyn_cast<GetElementPtrInst>(I);
        if (G) {
            if (!G->hasOneUse()) break;
            I = G->getNextNode();
        }
        auto *L = dyn_cast<LoadInst>(I);
        if (!L || !L->isVolatile() || L->isAtomic() || !L->getType()->isIntegerTy(8) ||
            L->getPointerAddressSpace() != AS_XDATA || !L->hasOneUse())
            break;
        if (n) {
            auto *step = dyn_cast<GEPOperator>(L->getPointerOperand());
            APInt offset(16, 0);
            if (!step || (G && G != L->getPointerOperand()) || step->getPointerOperand() != base ||
                !step->accumulateConstantOffset(DL, offset) || offset != n)
                break;
        }
        Value *data = L;
        I = L->getNextNode();
        int add = 0;
        if (I->getOpcode() == Instruction::Add && I->getOperand(0) == L && I->hasOneUse()) {
            auto *K = dyn_cast<ConstantInt>(I->getOperand(1));
            if (!K) break;
            add = int(K->getZExtValue());
            data = I;
            I = I->getNextNode();
        }
        auto *S = dyn_cast<StoreInst>(I);
        int addr = output(S);
        if (addr < 0) break;
        int other = -1, value = -1;
        if (auto *K = dyn_cast<ConstantInt>(S->getValueOperand())) {
            other = addr;
            value = int(K->getZExtValue());
            S = dyn_cast<StoreInst>(S->getNextNode());
            addr = output(S);
        }
        if (addr < 0 || S->getValueOperand() != data) break;
        if (!n) {
            dst = addr;
            prefix = other;
            fill = value;
            bias = add;
        } else if (addr != dst + int(n) || value != fill || add != bias ||
                   (prefix >= 0 && other != prefix + int(n))) {
            break;
        }
        next = S->getNextNode();
    }
    if (n < 4) return nullptr;

    Addr source = address(base, AS_XDATA);
    if (source.mode != Addr::XramConst && source.mode != Addr::XramPtr) return nullptr;
    setDptr(source);
    // Keep the incoming page live across the loop, including interrupts.
    // Allocate it like other bytes so the allocator handles spills and banks.
    Operand page = Operand::dir(kSfrXpage), saved = Operand::vreg(MF.newVReg());
    emit(Op::MOV, saved, page);
    emit(Op::MOV, page, Operand::imm(0xff));
    if (prefix >= 0) emit(Op::MOV, Operand::reg(R0), Operand::imm(prefix & 255));
    emit(Op::MOV, Operand::reg(R1), Operand::imm(dst & 255));

    // Amortize DJNZ without a remainder loop or a long backward branch.
    unsigned group = std::min(n, 6u);
    while (n % group) --group;
    Operand count = Operand::vreg(MF.newVReg()), tmp = Operand::vreg(MF.newVReg());
    int loop = newLabel();
    if (group < n) {
        emit(Op::MOV, count, Operand::imm(n / group));
        jump(loop);
        startBlock(loop);
    }
    for (unsigned i = 0; i < group; ++i) {
        emit(Op::MOVX, Operand::reg(A), Operand::of(Operand::IndDptr));
        if (bias) emit(Op::ADD, Operand::reg(A), Operand::imm(bias));
        if (prefix >= 0) {
            fromA(tmp);
            if (fill) movA(Operand::imm(fill));
            else emit(Op::CLR, Operand::reg(A));
            emit(Op::MOVX, Operand::of(Operand::IndR0), Operand::reg(A)).uses = bit(R0);
            movA(tmp);
        }
        emit(Op::MOVX, Operand::of(Operand::IndR1), Operand::reg(A)).uses = bit(R1);
        if (i + 1 < n) {
            emit(Op::INC, Operand::of(Operand::Dptr));
            if (prefix >= 0) emit(Op::INC, Operand::reg(R0));
            emit(Op::INC, Operand::reg(R1));
        }
    }
    if (group < n) {
        emit(Op::DJNZ, count, Operand::label(loop));
        startBlock(newLabel());
    }
    emit(Op::MOV, page, saved);
    return next;
}

// Carry up to three XRAM addresses around a loop instead of recomputing
// base + index on every access. The header reads each input once per
// iteration. Keep the last pointer on its element until the latch, so
// conditional stores can write it back. No calls or other DPTR users.
void Selector::findStreams() {
    domTree_ = std::make_unique<DominatorTree>(F);
    LoopInfo LI(*domTree_);
    for (Loop *L : LI.getLoopsInPreorder()) {
        auto *head = L->getHeader(), *tail = L->getLoopLatch();
        if (!tail || !L->isInnermost()) continue;
        auto *br = dyn_cast<CondBrInst>(tail->getTerminator());
        auto *cmp = br ? dyn_cast<ICmpInst>(br->getCondition()) : nullptr;
        if (!cmp || cmp->getParent() != tail || br->getSuccessor(0) == br->getSuccessor(1)) continue;
        auto *bound = dyn_cast<ConstantInt>(cmp->getOperand(1));
        if (!bound || !bound->getType()->isIntegerTy(8)) continue;
        // The next byte index must leave the loop before it wraps.
        auto pred = br->getSuccessor(0) == head ? cmp->getPredicate() : cmp->getInversePredicate();
        unsigned trips = unsigned(bound->getZExtValue());
        if (pred == ICmpInst::ICMP_ULE) ++trips;
        else if (pred != ICmpInst::ICMP_NE && pred != ICmpInst::ICMP_ULT) continue;
        // Two pointers cost nine bytes to set up. Avoid tiny loops.
        if (trips < 5 || trips > 255) continue;
        Value *next = cmp->getOperand(0);
        auto *relay = dyn_cast<PHINode>(next);
        // Rotation can leave a one-input phi on the edge after an early exit.
        if (relay) {
            if (relay->getParent() != tail || relay->getNumIncomingValues() != 1) continue;
            next = relay->getIncomingValue(0);
        }
        Value *index;
        if (!match(next, PatternMatch::m_Add(PatternMatch::m_Value(index), PatternMatch::m_One()))) continue;
        auto *iv = dyn_cast<PHINode>(index);
        if (!iv || iv->getParent() != head || iv->getNumIncomingValues() != 2 ||
            iv->getIncomingValueForBlock(tail) != cmp->getOperand(0) ||
            !match(iv->getIncomingValue(1 - iv->getBasicBlockIndex(tail)), PatternMatch::m_Zero())) continue;
        SmallVector<LoadInst *, 3> reads;
        SmallVector<StoreInst *, 2> writes;
        bool ok = true;
        for (auto *bb : L->blocks())
            for (Instruction &I : *bb) {
                if (auto *r = dyn_cast<LoadInst>(&I)) {
                    if (bb != head || r->isAtomic() || !I.getType()->isIntegerTy(8)) ok = false;
                    reads.push_back(r);
                } else if (auto *w = dyn_cast<StoreInst>(&I)) {
                    if (w->isAtomic() || !w->getValueOperand()->getType()->isIntegerTy(8)) ok = false;
                    writes.push_back(w);
                } else if (!isa<PHINode, ICmpInst, ZExtInst, TruncInst, GetElementPtrInst, CondBrInst, UncondBrInst>(I) &&
                           I.getOpcode() != Instruction::Add && I.getOpcode() != Instruction::Sub &&
                           I.getOpcode() != Instruction::And && I.getOpcode() != Instruction::Or &&
                           I.getOpcode() != Instruction::Xor)
                    ok = false;
            }
        if (!ok || reads.empty() || reads.size() > 3) continue;
        // The last stream uses DPTR, so a conditional store can write
        // the current element before advancing, even for a pure output.
        SmallVector<Value *, 3> ptrs;
        for (auto *r : reads) ptrs.push_back(r->getPointerOperand());
        if (!writes.empty() && writes.front()->getPointerOperand() != ptrs.back()) {
            if (reads.size() != 2 || !C.cpu->xpage) continue;
            ptrs.push_back(writes.front()->getPointerOperand());
        }
        for (auto *w : writes)
            if (w->getPointerOperand() != ptrs.back()) ok = false;
        if (!ok || (ptrs.size() > 1 && !C.cpu->dualDptr)) continue;
        Stream S{};
        S.latch = tail;
        for (size_t i = 0; i < ptrs.size(); ++i) {
            FoldedGEP g;
            if (ptrs[i]->getType()->getPointerAddressSpace() != AS_XDATA || !foldedGEP(ptrs[i], &g) ||
                g.index != iv || C.globals.at(g.base.gv).kind != GlobalPlace::Xram) {
                ok = false;
                break;
            }
            if (i + 1 == ptrs.size()) S.primary = g.base;
            else if (!i) S.firstInput = g.base;
            else S.secondInput = g.base;
        }
        if (!ok) continue;
        // R0 and R1 share a high byte. Check both ranges before
        // dropping any induction-variable instructions.
        auto page = [&](const PtrConst &ptr) -> int {
            if (!ptr.gv || !C.cpu->xpage) return -1;
            const auto &p = C.globals.at(ptr.gv);
            if (!p.onePage() || ptr.offset < 0 || uint64_t(ptr.offset) + trips > p.size) return -1;
            return int(p.addr >> 8);
        };
        int firstPage = page(S.firstInput);
        if (ptrs.size() == 3 && (firstPage < 0 || page(S.secondInput) != firstPage)) continue;
        // If only the addresses need the index, count down instead.
        // An early exit may also use the comparison or the index itself.
        auto addressOnly = [&](User *u) {
            if (u == next) return true;
            auto *z = dyn_cast<ZExtInst>(u);
            if (!z || !zextOnlyForFoldedGEPs(*z)) return false;
            for (User *g : z->users())
                for (User *a : g->users())
                    if (!L->contains(cast<Instruction>(a))) return false;
            return true;
        };
        if (cmp->hasOneUse() && (!relay || next->hasOneUse()) && cmp->getOperand(0)->hasNUses(2) &&
            llvm::all_of(iv->users(), addressOnly)) {
            S.counter = Operand::vreg(MF.newVReg());
            S.trips = trips;
            omitted_.insert(iv);
            if (relay) omitted_.insert(relay);
            omitted_.insert(cast<Instruction>(next));
        }
        if (firstPage >= 0) {
            S.savedPage = Operand::vreg(MF.newVReg());
            SmallVector<Loop::Edge, 4> exits;
            L->getExitEdges(exits);
            for (auto edge : exits) restorePage_[edge] = S.savedPage;
        }
        streams_[head] = S;
        if (ptrs.size() > 1) streamed_[reads[0]] = firstPage >= 0 ? Pointer::PagedR0 : Pointer::Secondary;
        if (ptrs.size() == 3) streamed_[reads[1]] = Pointer::PagedR1;
        if (ptrs.size() == reads.size()) streamed_[reads.back()] = Pointer::Primary;
        for (auto *w : writes) streamed_[w] = Pointer::Primary;
        backedges_[br] = head;
    }
}

void Selector::selectLoad(LoadInst &I) {
    if (auto it = streamed_.find(&I); it != streamed_.end()) {
        Operand inscon = Operand::dir(kSfrInscon);
        if (it->second == Pointer::PagedR0 || it->second == Pointer::PagedR1) {
            Phys r = it->second == Pointer::PagedR0 ? R0 : R1;
            emit(Op::MOVX, Operand::reg(A), Operand::of(r == R0 ? Operand::IndR0 : Operand::IndR1)).uses = bit(r);
            emit(Op::INC, Operand::reg(r));
            fromA(dst(&I, 0));
            return;
        }
        if (it->second == Pointer::Secondary) emit(Op::INC, inscon);
        emit(Op::MOVX, Operand::reg(A), Operand::of(Operand::IndDptr));
        if (it->second == Pointer::Secondary) {
            emit(Op::INC, Operand::of(Operand::Dptr));
            emit(Op::DEC, inscon);
        }
        fromA(dst(&I, 0));
        return;
    }
    Value *ptr = I.getPointerOperand();
    Addr a = address(ptr, ptr->getType()->getPointerAddressSpace());
    if (failed_) return;
    std::vector<Operand> out;
    for (unsigned i = 0; i < sizeOf(&I); ++i) out.push_back(dst(&I, i));
    loadBytes(a, out, I.isVolatile());
}

void Selector::selectStore(StoreInst &I) {
    if (streamed_.count(&I)) {
        toA(I.getValueOperand(), 0);
        emit(Op::MOVX, Operand::of(Operand::IndDptr), Operand::reg(A));
        return;
    }
    Value *ptr = I.getPointerOperand();
    Value *v = I.getValueOperand();
    Addr a = address(ptr, ptr->getType()->getPointerAddressSpace());
    if (failed_) return;
    const LoadInst *L;
    const BinaryOperator *B;
    if (directRmw(&I, &L, &B)) {
        Operand y = byteOf(B->getOperand(B->getOperand(0) == L ? 1 : 0), 0);
        if (y.kind != Operand::Imm && y.kind != Operand::ImmSym) {
            movA(y);
            y = Operand::reg(A);
        }
        unsigned opc = B->getOpcode();
        emit(opc == Instruction::And ? Op::ANL : opc == Instruction::Or ? Op::ORL : Op::XRL, a.base, y);
        return;
    }
    std::vector<Operand> in;
    for (unsigned i = 0; i < sizeOf(v); ++i) in.push_back(byteOf(v, i));
    storeBytes(a, in, I.isVolatile());
}

void Selector::selectGEP(GetElementPtrInst &I) {
    // address = base + constant + sum(index * scale)
    APInt constOff(16, 0);
    SmallVector<std::pair<Value *, uint64_t>, 4> vars;
    Type *ty = I.getSourceElementType();
    auto idx = I.idx_begin();
    // First index scales by the source element size.
    for (unsigned k = 0; idx != I.idx_end(); ++idx, ++k) {
        Value *v = *idx;
        uint64_t scale;
        if (k == 0) {
            scale = DL.getTypeAllocSize(ty).getFixedValue();
        } else if (auto *ST = dyn_cast<StructType>(ty)) {
            unsigned field = unsigned(cast<ConstantInt>(v)->getZExtValue());
            constOff += APInt(16, DL.getStructLayout(ST)->getElementOffset(field).getFixedValue());
            ty = ST->getElementType(field);
            continue;
        } else {
            ty = ty->isArrayTy() ? ty->getArrayElementType() : ty;
            scale = DL.getTypeAllocSize(ty).getFixedValue();
        }
        if (auto *CI = dyn_cast<ConstantInt>(v)) constOff += APInt(16, uint64_t(CI->getSExtValue() * int64_t(scale)), false, /*implicitTrunc=*/true);
        else vars.push_back({v, scale});
    }
    Value *base = I.getPointerOperand();
    Operand d0 = dst(&I, 0), d1 = dst(&I, 1);
    std::vector<Operand> tmp;
    // The address of an object joins the first index as immediates. Any
    // other base goes to the result first.
    PtrConst object;
    bool immediate = !vars.empty() && isa<Constant>(base) && ptrConst(cast<Constant>(base), object);
    if (immediate) object.offset += constOff.getSExtValue();
    else addConst16(tmp, byteOf(base, 0), byteOf(base, 1), constOff.getSExtValue(), d0, d1);
    for (auto [v, scale] : vars) {
        // t = v * scale as 16 bits, then d += t.
        unsigned vn = sizeOf(v);
        Operand v0 = byteOf(v, 0), v1 = vn > 1 ? byteOf(v, 1) : Operand::imm(0);
        if (vn == 1 && !cast<IntegerType>(v->getType())->isIntegerTy(1)) {
            // Narrow indices are sign-extended by GEP semantics.
            int t = MF.newVReg();
            movA(v0);
            emit(Op::RLC, Operand::reg(A));
            emit(Op::SUBB, Operand::reg(A), Operand::reg(A));
            emit(Op::MOV, Operand::vreg(t), Operand::reg(A));
            v1 = Operand::vreg(t);
        }
        // Double small powers of two. For a byte index one MUL AB
        // gives both halves, with no intermediate copies.
        bool byteIndex = isZero(v1);
        bool doubling = isPowerOf2_64(scale) && (scale > 255 || (!byteIndex && scale < 8));
        Operand t0, t1;
        if (scale == 1) {
            t0 = v0;
            t1 = v1;
        } else if (scale == 2 && byteIndex) {
            t0 = Operand::vreg(MF.newVReg());
            t1 = Operand::vreg(MF.newVReg());
            movA(v0);
            emit(Op::ADD, Operand::reg(A), Operand::reg(A));
            fromA(t0);
            movA(Operand::imm(0));
            emit(Op::RLC, Operand::reg(A));
            fromA(t1);
        } else if (doubling) {
            int a = MF.newVReg(), b = MF.newVReg();
            copy(Operand::vreg(a), v0);
            copy(Operand::vreg(b), v1);
            for (uint64_t s = scale; s > 1; s >>= 1) {
                movA(Operand::vreg(a));
                emit(Op::ADD, Operand::reg(A), Operand::reg(A));
                fromA(Operand::vreg(a));
                movA(Operand::vreg(b));
                emit(Op::RLC, Operand::reg(A));
                fromA(Operand::vreg(b));
            }
            t0 = Operand::vreg(a);
            t1 = Operand::vreg(b);
        } else {
            // 16 x 8 multiply by the constant scale (scale < 256 assumed).
            if (scale > 255) {
                fail("GEP scale above 255");
                return;
            }
            movA(v0);
            emit(Op::MOV, Operand::reg(B), Operand::imm(int(scale)));
            emit(Op::MUL).defs = bit(A) | bit(B) | bit(CY);
            if (byteIndex) {
                t0 = Operand::reg(A);
                t1 = Operand::reg(B);
            } else {
                t0 = Operand::vreg(MF.newVReg());
                t1 = Operand::vreg(MF.newVReg());
                fromA(t0);
                emit(Op::MOV, t1, Operand::reg(B));
                movA(v1);
                emit(Op::MOV, Operand::reg(B), Operand::imm(int(scale)));
                emit(Op::MUL).defs = bit(A) | bit(B) | bit(CY);
                emit(Op::ADD, Operand::reg(A), t1);
                fromA(t1);
            }
        }
        if (!immediate && t0.isReg(A)) {
            emit(Op::ADD, Operand::reg(A), d0);
        } else {
            movA(immediate ? t0 : d0);
            emit(Op::ADD, Operand::reg(A), immediate ? ptrConstByte(object, 0) : t0);
        }
        fromA(d0);
        movA(immediate ? t1 : d1);
        emit(Op::ADDC, Operand::reg(A), immediate ? ptrConstByte(object, 1) : t1);
        fromA(d1);
        immediate = false;
    }
}

// Copies and fills of more bytes than this become a counted loop. A copy
// loop with two data pointers takes 21 bytes of code between two objects,
// less than 6 unrolled bytes; with one pointer it saves both in registers.
constexpr uint64_t kCopyUnroll = 8, kDualCopyUnroll = 5;

// A counted loop that fills XRAM at d with value, or copies to it from
// XRAM or code at src, one byte at a time in ascending order. The pointers
// stay in registers between iterations and pass through DPTR in turn; a
// fill keeps its pointer in DPTR and the value in A. With a second data
// pointer (CpuProfile::dualDptr), a copy keeps the source in DPTR and the
// destination in DPTR1, selected only around the store: interrupt handlers
// that use DPTR save INSCON and clear it (Backend::insertFrameCode). The
// count runs down in one byte, or two for more than 256 bytes. False if
// the address spaces need another form.
bool Selector::copyLoop(Addr &d, Addr *src, uint64_t n, Value *value) {
    auto xram = [](const Addr &a) { return a.mode == Addr::XramConst || a.mode == Addr::XramPtr; };
    auto code = [](const Addr &a) { return a.mode == Addr::CodeConst || a.mode == Addr::CodePtr; };
    if (!xram(d) || n > 0xffff || (src && !xram(*src) && !code(*src))) return false;
    // The 16-bit address in two registers.
    auto pointer = [&](Addr &a) {
        Operand lo = Operand::vreg(MF.newVReg()), hi = Operand::vreg(MF.newVReg());
        if ((a.mode == Addr::XramConst || a.mode == Addr::CodeConst) && a.base.kind == Operand::ImmSym) {
            copy(lo, Operand::immSym(a.base.sym, a.base.offset, 0));
            copy(hi, Operand::immSym(a.base.sym, a.base.offset, 1));
        } else if (a.mode == Addr::XramConst || a.mode == Addr::CodeConst) {
            copy(lo, Operand::imm(a.base.value & 0xff));
            copy(hi, Operand::imm((a.base.value >> 8) & 0xff));
        } else if (!a.symIndex && !a.genericXram) {
            copy(lo, a.lo);
            copy(hi, a.hi);
        } else {
            setDptr(a);
            emit(Op::MOV, lo, Operand::reg(DPL));
            emit(Op::MOV, hi, Operand::reg(DPH));
        }
        return std::pair{lo, hi};
    };
    unsigned low = unsigned(n & 0xff), high = unsigned(n >> 8) + (low ? 1 : 0);
    Operand clo = Operand::vreg(MF.newVReg()), chi;
    int loop = newLabel();
    auto counter = [&] {
        emit(Op::MOV, clo, Operand::imm(int(low)));
        if (n > 256) {
            chi = Operand::vreg(MF.newVReg());
            emit(Op::MOV, chi, Operand::imm(int(high)));
        }
    };
    auto load = [&] {
        if (code(*src)) {
            emit(Op::CLR, Operand::reg(A));
            emit(Op::MOVC, Operand::reg(A), Operand::of(Operand::AtADptr));
        } else {
            emit(Op::MOVX, Operand::reg(A), Operand::of(Operand::IndDptr));
        }
    };
    Operand saved;
    // Keep DPTR on the possibly crossing side. INC R0 is sufficient
    // on the other side, even if the last increment wraps. Leave
    // interrupt handlers on the existing dual-DPTR path.
    if (src && C.cpu->xpage && !MF.interrupt && !MF.naked && (d.pageRoom >= n || src->pageRoom >= n)) {
        bool pagedDst = d.pageRoom >= n;
        Operand base = pagedDst ? d.base : src->base;
        setDptr(pagedDst ? *src : d);
        saved = Operand::vreg(MF.newVReg());
        emit(Op::MOV, saved, Operand::dir(kSfrXpage));
        emit(Op::MOV, Operand::dir(kSfrXpage), Operand::immSym(base.sym, base.offset, 1));
        emit(Op::MOV, Operand::reg(R0), Operand::immSym(base.sym, base.offset, 0));
        counter();
        jump(loop);
        startBlock(loop);
        if (!pagedDst) {
            emit(Op::MOVX, Operand::reg(A), Operand::of(Operand::IndR0)).uses = bit(R0);
            emit(Op::MOVX, Operand::of(Operand::IndDptr), Operand::reg(A));
        } else {
            load();
            emit(Op::MOVX, Operand::of(Operand::IndR0), Operand::reg(A)).uses = bit(R0);
        }
        emit(Op::INC, Operand::reg(R0));
        emit(Op::INC, Operand::of(Operand::Dptr));
    } else if (src && C.cpu->dualDptr) {
        // DPL1 and DPH1 are written directly while DPS is clear.
        Operand dpl1 = Operand::dir(int(kSfrDpl1)), dph1 = Operand::dir(int(kSfrDph1));
        Operand inscon = Operand::dir(int(kSfrInscon));
        if ((d.mode == Addr::XramConst) && d.base.kind == Operand::ImmSym) {
            emit(Op::MOV, dpl1, Operand::immSym(d.base.sym, d.base.offset, 0));
            emit(Op::MOV, dph1, Operand::immSym(d.base.sym, d.base.offset, 1));
        } else if (d.mode == Addr::XramConst) {
            emit(Op::MOV, dpl1, Operand::imm(d.base.value & 0xff));
            emit(Op::MOV, dph1, Operand::imm((d.base.value >> 8) & 0xff));
        } else if (!d.symIndex && !d.genericXram) {
            emit(Op::MOV, dpl1, d.lo);
            emit(Op::MOV, dph1, d.hi);
        } else {
            setDptr(d);
            emit(Op::MOV, dpl1, Operand::reg(DPL));
            emit(Op::MOV, dph1, Operand::reg(DPH));
        }
        setDptr(*src);
        counter();
        jump(loop);
        startBlock(loop);
        load();
        emit(Op::INC, Operand::of(Operand::Dptr));
        emit(Op::INC, inscon); // DPS: 0 to 1, the other bits are clear
        emit(Op::MOVX, Operand::of(Operand::IndDptr), Operand::reg(A));
        emit(Op::INC, Operand::of(Operand::Dptr));
        emit(Op::DEC, inscon);
    } else if (!src) {
        setDptr(d);
        Operand v = byteOf(value, 0);
        if (v.kind == Operand::Imm && (v.value & 0xff) == 0) emit(Op::CLR, Operand::reg(A));
        else movA(v);
        counter();
        jump(loop);
        startBlock(loop);
        emit(Op::MOVX, Operand::of(Operand::IndDptr), Operand::reg(A));
        emit(Op::INC, Operand::of(Operand::Dptr));
    } else {
        auto [slo, shi] = pointer(*src);
        auto [dlo, dhi] = pointer(d);
        counter();
        jump(loop);
        startBlock(loop);
        emit(Op::MOV, Operand::reg(DPL), slo);
        emit(Op::MOV, Operand::reg(DPH), shi);
        load();
        emit(Op::INC, Operand::of(Operand::Dptr));
        emit(Op::MOV, slo, Operand::reg(DPL));
        emit(Op::MOV, shi, Operand::reg(DPH));
        emit(Op::MOV, Operand::reg(DPL), dlo);
        emit(Op::MOV, Operand::reg(DPH), dhi);
        emit(Op::MOVX, Operand::of(Operand::IndDptr), Operand::reg(A));
        emit(Op::INC, Operand::of(Operand::Dptr));
        emit(Op::MOV, dlo, Operand::reg(DPL));
        emit(Op::MOV, dhi, Operand::reg(DPH));
    }
    emit(Op::DJNZ, clo, Operand::label(loop));
    if (n > 256) emit(Op::DJNZ, chi, Operand::label(loop));
    startBlock(newLabel());
    if (saved.isVReg()) emit(Op::MOV, Operand::dir(kSfrXpage), saved);
    return true;
}

void Selector::selectMemIntrinsic(MemIntrinsic &I) {
    // Inline loops: the runtime functions are not guaranteed to be linked.
    Value *dstPtr = I.getDest();
    auto *len = dyn_cast<ConstantInt>(I.getLength());
    if (!len) {
        fail("memory intrinsic with a variable length");
        return;
    }
    uint64_t n = len->getZExtValue();
    unsigned das = dstPtr->getType()->getPointerAddressSpace();
    if (n > (C.cpu->dualDptr && isa<MemCpyInst>(&I) ? kDualCopyUnroll : kCopyUnroll)) {
        Addr d = address(dstPtr, das);
        if (auto *MS = dyn_cast<MemSetInst>(&I)) {
            if (copyLoop(d, nullptr, n, MS->getValue())) return;
        } else if (isa<MemCpyInst>(&I)) { // ascending order: not for memmove
            Value *srcPtr = cast<MemTransferInst>(&I)->getSource();
            Addr s = address(srcPtr, srcPtr->getType()->getPointerAddressSpace());
            if (copyLoop(d, &s, n, nullptr)) return;
        }
    }
    if (auto *MS = dyn_cast<MemSetInst>(&I)) {
        // Byte-by-byte through an address computed once per byte (small n).
        if (n > 64) {
            fail("large memset intrinsic");
            return;
        }
        Addr a = address(dstPtr, das);
        std::vector<Operand> vals(n, byteOf(MS->getValue(), 0));
        storeBytes(a, vals, I.isVolatile());
        return;
    }
    auto *MT = cast<MemTransferInst>(&I);
    Value *srcPtr = MT->getSource();
    if (n > 64) {
        fail("large memcpy intrinsic");
        return;
    }
    Addr s = address(srcPtr, srcPtr->getType()->getPointerAddressSpace());
    Addr d = address(dstPtr, das);
    std::vector<Operand> tmp;
    for (uint64_t i = 0; i < n; ++i) tmp.push_back(Operand::vreg(MF.newVReg()));
    loadBytes(s, tmp, I.isVolatile());
    storeBytes(d, tmp, I.isVolatile());
}

void Selector::selectCall(CallInst &I) {
    if (auto *IA = dyn_cast<InlineAsm>(I.getCalledOperand())) {
        std::string text = IA->getAsmString().str();
        std::string out;
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '$' && i + 1 < text.size() && text[i + 1] == '$') ++i;
            out += text[i];
        }
        Inst &a = emit(Op::ASM);
        a.text = out;
        a.defs = kAllPhys;
        a.uses = kAllPhys;
        return;
    }
    if (MF.naked) {
        fail("naked functions may only contain inline assembly");
        return;
    }
    if (auto *MI = dyn_cast<MemIntrinsic>(&I)) return selectMemIntrinsic(*MI);
    Function *callee = I.getCalledFunction();
    if (callee && callee->isIntrinsic()) {
        fail("unsupported intrinsic " + callee->getName().str());
        return;
    }
    if (callee && callee->getName() == kCriticalEnter) {
        emit(Op::MOV, Operand::reg(CY), Operand::bitAddr(0xaf)); // EA
        emit(Op::CLR, Operand::bitAddr(0xaf));
        emit(Op::CLR, Operand::reg(A));
        emit(Op::RLC, Operand::reg(A));
        fromA(dst(&I, 0));
        return;
    }
    if (callee && callee->getName() == kCriticalRestore) {
        toA(I.getArgOperand(0), 0);
        emit(Op::RRC, Operand::reg(A));
        emit(Op::MOV, Operand::bitAddr(0xaf), Operand::reg(CY));
        return;
    }
    bool naked = callee && callee->hasFnAttribute(Attribute::Naked);
    Inst P(Op::PCOPY);
    P.src = srcInst_;
    unsigned k = 0;
    PhysMask argRegs = 0;
    for (Value *arg : I.args()) {
        unsigned n = sizeOf(arg);
        for (unsigned b = 0; b < n; ++b, ++k) {
            if (naked && k >= 4) {
                fail("too many argument bytes for a naked function");
                return;
            }
            if (k >= 8) {
                if (!callee) {
                    fail("indirect call with more than 8 bytes of arguments");
                    return;
                }
                Operand slot = Operand::symDir(C.intern("__oa" + C.asmName(*callee)), int(k - 8));
                Operand v = byteOf(arg, b);
                if (v.kind == Operand::ImmSym || v.kind == Operand::Imm || v.isVReg()) {
                    emit(Op::MOV, slot, v);
                } else {
                    movA(v);
                    emit(Op::MOV, slot, Operand::reg(A));
                }
                continue;
            }
            Phys r = naked ? kNakedArgRegs[k] : C.argumentReg(callee, k);
            P.dsts.push_back(Operand::reg(r));
            P.srcs.push_back(byteOf(arg, b));
            argRegs |= bit(r);
        }
    }
    Operand target;
    if (callee) {
        target = Operand::func(C.funcSym(callee));
    }
    if (!callee) {
        // Indirect: DPTR holds the target; __mcc51_icall jumps to it.
        Value *fp = I.getCalledOperand();
        P.dsts.push_back(Operand::reg(DPL));
        P.srcs.push_back(byteOf(fp, 0));
        P.dsts.push_back(Operand::reg(DPH));
        P.srcs.push_back(byteOf(fp, 1));
        argRegs |= bit(DPL) | bit(DPH);
        target = Operand::func(C.helper("__mcc51_icall"));
    }
    if (!P.dsts.empty()) MF.blocks[cur_].insts.push_back(std::move(P));
    Inst &call = emit(Op::LCALL, target);
    call.uses = argRegs;
    call.defs = kAllPhys;
    unsigned rn = I.getType()->isVoidTy() ? 0 : sizeOf(&I);
    if (rn && !I.use_empty()) {
        if (naked) {
            fail("naked functions cannot return values");
            return;
        }
        Inst R(Op::PCOPY);
        R.src = srcInst_;
        for (unsigned b = 0; b < rn && b < 8; ++b) {
            R.dsts.push_back(dst(&I, b));
            R.srcs.push_back(Operand::reg(kArgRegs[b]));
        }
        MF.blocks[cur_].insts.push_back(std::move(R));
    }
}

void Selector::phiCopies(const BasicBlock *from, const BasicBlock *to) {
    if (auto it = restorePage_.find({from, to}); it != restorePage_.end())
        emit(Op::MOV, Operand::dir(kSfrXpage), it->second);
    if (auto it = streams_.find(to); it != streams_.end() && from != it->second.latch) {
        const auto &[tail, p, q, r, counter, saved, trips] = it->second;
        if (trips) emit(Op::MOV, counter, Operand::imm(int(trips)));
        if (saved.isVReg()) {
            emit(Op::MOV, saved, Operand::dir(kSfrXpage));
            emit(Op::MOV, Operand::dir(kSfrXpage), Operand::immSym(q.sym, int(q.offset), 1));
            emit(Op::MOV, Operand::reg(R0), Operand::immSym(q.sym, int(q.offset), 0));
            if (r.sym >= 0) emit(Op::MOV, Operand::reg(R1), Operand::immSym(r.sym, int(r.offset), 0));
        } else if (q.sym >= 0) {
            emit(Op::MOV, Operand::dir(kSfrDpl1), Operand::immSym(q.sym, int(q.offset), 0));
            emit(Op::MOV, Operand::dir(kSfrDph1), Operand::immSym(q.sym, int(q.offset), 1));
        }
        emit(Op::MOV, Operand::of(Operand::Dptr), Operand::immSym(p.sym, int(p.offset), 2));
    }
    Inst P(Op::PCOPY);
    P.src = srcInst_;
    for (const PHINode &phi : to->phis()) {
        if (phi.use_empty() || omitted_.count(&phi)) continue;
        Value *in = phi.getIncomingValueForBlock(from);
        unsigned n = sizeOf(&phi);
        for (unsigned i = 0; i < n; ++i) {
            Operand s = byteOf(in, i), d = dst(&phi, i);
            if (s == d) continue;
            P.dsts.push_back(d);
            P.srcs.push_back(s);
        }
    }
    if (!P.dsts.empty()) MF.blocks[cur_].insts.push_back(std::move(P));
}

void Selector::selectTerminator(Instruction &I) {
    BasicBlock *BB = I.getParent();
    // The label of the next IR block is laid out next unless internal
    // blocks intervene; edge blocks are appended right after this block.
    BasicBlock *nextBB = BB->getNextNode();
    int next = nextBB ? labelOf_[nextBB] : -1;

    auto target = [&](BasicBlock *succ) -> int {
        // A successor with phis gets an edge block for the copies when this
        // block has several successors.
        return labelOf_[succ];
    };

    if (auto *Ret = dyn_cast<ReturnInst>(&I)) {
        if (MF.naked) return;
        Inst P(Op::PCOPY);
        P.src = srcInst_;
        PhysMask used = 0;
        if (Value *v = Ret->getReturnValue()) {
            unsigned n = sizeOf(v);
            for (unsigned i = 0; i < n && i < 8; ++i) {
                P.dsts.push_back(Operand::reg(kArgRegs[i]));
                P.srcs.push_back(byteOf(v, i));
                used |= bit(kArgRegs[i]);
            }
        }
        if (!P.dsts.empty()) MF.blocks[cur_].insts.push_back(std::move(P));
        emit(MF.interrupt ? Op::RETI : Op::RET).uses = used;
        return;
    }
    if (isa<UnreachableInst>(&I)) {
        if (MF.naked) return;
        // Keep a defined state: spin rather than run into the next function.
        int self = newLabel();
        startBlock(self);
        jump(self);
        return;
    }
    if (auto *Br = dyn_cast<UncondBrInst>(&I)) {
        BasicBlock *succ = Br->getSuccessor();
        phiCopies(BB, succ);
        if (labelOf_[succ] != next) jump(labelOf_[succ]);
        return;
    }
    if (auto *Br = dyn_cast<CondBrInst>(&I)) {
        BasicBlock *T = Br->getSuccessor(0), *Fl = Br->getSuccessor(1);
        // Page restoration, like a phi copy, belongs to one edge only.
        bool tPhi = !T->phis().empty() || restorePage_.count({BB, T});
        bool fPhi = !Fl->phis().empty() || restorePage_.count({BB, Fl});
        int Lt = tPhi ? newLabel() : target(T);
        int Lf = fPhi ? newLabel() : target(Fl);
        int fallthrough = fPhi ? Lf : (tPhi ? Lt : next);
        BasicBlock *head = backedges_.lookup(Br);
        if (head) emit(Op::INC, Operand::of(Operand::Dptr));
        if (head && streams_[head].trips) {
            branch(Op::DJNZ, streams_[head].counter, {}, head == T ? Lt : Lf);
            int exit = head == T ? Lf : Lt;
            if (exit != fallthrough) jump(exit);
        } else {
            condBranch(Br->getCondition(), Lt, Lf, fallthrough);
        }
        // Edge blocks follow in the order the fallthrough expects.
        auto edge = [&](int label, BasicBlock *succ) {
            startBlock(label);
            phiCopies(BB, succ);
            jump(labelOf_[succ]);
        };
        if (fPhi) edge(Lf, Fl);
        if (tPhi) edge(Lt, T);
        if (!fPhi && !tPhi && fallthrough != next && next >= 0) {
            // condBranch ended with an explicit jump; nothing to do.
        }
        return;
    }
    if (auto *Sw = dyn_cast<SwitchInst>(&I)) {
        Value *cond = Sw->getCondition();
        unsigned n = sizeOf(cond);
        std::vector<std::pair<int, BasicBlock *>> edges;
        auto labelFor = [&](BasicBlock *succ) {
            if (succ->phis().empty()) return labelOf_[succ];
            int l = newLabel();
            edges.push_back({l, succ});
            return l;
        };
        // One label per successor, so that phi copies are made once per edge.
        DenseMap<BasicBlock *, int> succLabel;
        auto labelOnce = [&](BasicBlock *succ) {
            auto [it, fresh] = succLabel.try_emplace(succ, 0);
            if (fresh) it->second = labelFor(succ);
            return it->second;
        };
        BasicBlock *defBB = Sw->getDefaultDest();
        bool defUnreachable = isa<UnreachableInst>(defBB->getFirstNonPHIOrDbg());
        // Cases grouped by their upper bytes, in order of first appearance.
        // Each group compares the upper bytes once, then either walks the
        // low byte with a running difference (add a,#(previous - value);
        // jz case) or, when that is larger, jumps through a table.
        std::vector<std::pair<uint64_t, std::vector<std::pair<int, int>>>> groups;
        for (auto &cs : Sw->cases()) {
            uint64_t v = cs.getCaseValue()->getZExtValue();
            int L = labelOnce(cs.getCaseSuccessor());
            auto it = std::find_if(groups.begin(), groups.end(), [&](const auto &g) { return g.first == v >> 8; });
            if (it == groups.end()) it = groups.insert(groups.end(), {v >> 8, {}});
            it->second.push_back({int(v & 0xff), L});
        }
        for (auto &[upper, cases] : groups) {
            int next = newLabel();
            for (unsigned i = 1; i < n; ++i) {
                toA(cond, i);
                branch(Op::CJNE, Operand::reg(A), Operand::imm(int((upper >> (8 * (i - 1))) & 0xff)), next);
            }
            toA(cond, 0);
            int lo = 255, hi = 0;
            for (auto [v, L] : cases) lo = std::min(lo, v), hi = std::max(hi, v);
            int range = hi - lo + 1, count = int(cases.size());
            // Estimated bytes: a chain case is an add and a jz, often relaxed
            // to jnz .+5; ljmp. A table needs a range check unless the
            // default is unreachable.
            int check = defUnreachable ? 0 : 7;
            int chain = 6 * count;
            int tab3 = range <= 85 ? 8 + 3 * range + check : INT_MAX;
            int tab2 = range <= 128 ? 18 + 2 * range + check : INT_MAX;
            if (std::min(tab3, tab2) < chain && count >= 4) {
                int def = labelOnce(defBB);
                if (lo) emit(Op::ADD, Operand::reg(A), Operand::imm(-lo & 0xff));
                if (!defUnreachable) {
                    int in = newLabel();
                    branch(Op::CJNE, Operand::reg(A), Operand::imm(range), in);
                    startBlock(in);
                    branch(Op::JNC, {}, {}, def);
                }
                Inst &J = emit(Op::JTAB, Operand::imm(tab3 <= tab2 ? 3 : 2));
                J.srcs.assign(size_t(range), Operand::label(def));
                for (auto [v, L] : cases) J.srcs[size_t(v - lo)] = Operand::label(L);
                J.uses = bit(A);
                J.defs = bit(A) | bit(B) | bit(DPL) | bit(DPH) | bit(CY);
            } else {
                int prev = 0;
                for (auto [v, L] : cases) {
                    if (v != prev) emit(Op::ADD, Operand::reg(A), Operand::imm((prev - v) & 0xff));
                    prev = v;
                    branch(Op::JZ, {}, {}, L);
                }
            }
            startBlock(next);
        }
        jump(labelOnce(defBB));
        for (auto &[l, succ] : edges) {
            startBlock(l);
            phiCopies(BB, succ);
            jump(labelOf_[succ]);
        }
        return;
    }
    fail(std::string("unsupported terminator: ") + I.getOpcodeName());
}

} // namespace

bool selectFunction(Context &C, Function &F, mir::Function &MF) {
    Selector S(C, F, MF);
    return S.run();
}

} // namespace mcc51

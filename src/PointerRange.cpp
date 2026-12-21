// Proof that conversions from qualified to generic pointers stay inside the
// generic pointer map (docs/ABI.md). XDATA above 0x3eff and CODE above
// 0xc000 have no generic value: converting such an address would name a byte
// in the other memory.
//
// Constant addresses are checked directly. For computed ones, the analysis
// follows every qualified pointer that may lie outside the map (made from an
// integer without a known bound, or pointing into an absolute object beyond
// the map) through the whole program, and rejects conversions it can reach.
// Pointers to ordinary objects always fit, so code that only takes their
// addresses needs no proof. Arithmetic is assumed to stay inside the object
// an address names, as C requires. The opposite conversion is not checked:
// the optimizer speculates it on paths where the pointer is never used.
#include "Program.h"
#include "Target.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/Analysis/WithCache.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Operator.h>
#include <llvm/Support/FormatVariadic.h>

#include <optional>

using namespace llvm;

namespace mcc51 {

namespace {

// Highest address of a qualified space with a generic value. For CODE this
// is one past the window, which compares and subtracts correctly.
unsigned lastMapped(unsigned as) { return as == AS_XDATA ? kGenericXdataEnd - kGenericXdataBase - 1 : kGenericCodeEnd; }

bool isMappedSpace(unsigned as) { return as == AS_XDATA || as == AS_CODE; }

unsigned spaceOf(const Value *V) { return V->getType()->isPointerTy() ? V->getType()->getPointerAddressSpace() : ~0u; }

std::string outside(unsigned as, uint64_t addr) {
    return formatv("{0} address {1:x4} is outside the generic pointer map", as == AS_XDATA ? "XDATA" : "CODE", addr);
}

class RangeCheck {
    Module &M;
    const DataLayout &DL;
    std::function<void(const std::string &, const std::string &)> report;
    DenseMap<const Value *, std::string> reach_; // may exceed the map -> origin
    std::map<unsigned, std::string> memory_;     // spaces whose stored pointers may
    SmallPtrSet<const Constant *, 32> seen_;
    bool changed_ = false;

    // The address a constant names in its own space, if it is numeric.
    std::optional<uint64_t> address(const Constant *K) {
        if (isa<ConstantPointerNull>(K)) return 0;
        if (auto *GV = dyn_cast<GlobalVariable>(K)) {
            if (MDNode *at = GV->getMetadata(kMDAt)) return mdconst::extract<ConstantInt>(at->getOperand(0))->getZExtValue();
            return std::nullopt;
        }
        auto *CE = dyn_cast<ConstantExpr>(K);
        if (!CE) return std::nullopt;
        if (CE->getOpcode() == Instruction::IntToPtr) {
            auto *CI = dyn_cast<ConstantInt>(CE->getOperand(0));
            return CI ? std::optional<uint64_t>(CI->getZExtValue() & 0xffff) : std::nullopt;
        }
        if (CE->getOpcode() == Instruction::GetElementPtr) {
            APInt off(16, 0);
            auto base = address(CE->getOperand(0));
            if (!base || !cast<GEPOperator>(CE)->accumulateConstantOffset(DL, off)) return std::nullopt;
            return (*base + off.getZExtValue()) & 0xffff;
        }
        if (CE->getOpcode() == Instruction::AddrSpaceCast) {
            auto from = address(CE->getOperand(0));
            if (!from || !*from) return from;
            unsigned a = spaceOf(CE->getOperand(0)), b = spaceOf(CE);
            if (a == AS_XDATA && b == AS_GENERIC) return (*from + kGenericXdataBase) & 0xffff;
            if (a == AS_GENERIC && b == AS_XDATA) return (*from - kGenericXdataBase) & 0xffff;
            return from;
        }
        return std::nullopt;
    }

    // Conversions inside a constant, at the place that uses it.
    void checkConstant(const Constant *K, const std::string &loc) {
        if (isa<GlobalValue>(K)) return;
        if (auto *CE = dyn_cast<ConstantExpr>(K); CE && CE->getOpcode() == Instruction::AddrSpaceCast) {
            unsigned from = spaceOf(CE->getOperand(0)), to = spaceOf(CE);
            if (auto a = address(CE->getOperand(0)); a && isMappedSpace(from) && to == AS_GENERIC && *a > lastMapped(from))
                report(loc, outside(from, *a));
        }
        for (const Use &U : K->operands())
            if (auto *C = dyn_cast<Constant>(U.get())) checkConstant(C, loc);
    }

    // Why V, a pointer in XDATA or CODE, may lie outside the map.
    std::string origin(const Value *V) {
        if (auto it = reach_.find(V); it != reach_.end()) return it->second;
        auto *K = dyn_cast<Constant>(V);
        if (!K || !isMappedSpace(spaceOf(V))) return "";
        unsigned last = lastMapped(spaceOf(V));
        if (auto a = address(K); a && *a > last) return formatv("the address {0:x4}", *a);
        // Arithmetic on an absolute object can reach all of it.
        const Value *base = K->stripInBoundsConstantOffsets();
        if (auto *GV = dyn_cast<GlobalVariable>(base))
            if (auto a = address(GV); a && *a + DL.getTypeAllocSize(GV->getValueType()).getFixedValue() > last + 1)
                return "the object '" + GV->getName().str() + "'";
        return "";
    }
    void mark(const Value *V, const std::string &why) {
        if (!why.empty() && isMappedSpace(spaceOf(V))) changed_ |= reach_.try_emplace(V, why).second;
    }
    void remember(const Value *V) {
        if (std::string why = origin(V); !why.empty()) changed_ |= memory_.try_emplace(spaceOf(V), why).second;
    }
    void rememberAll(const Constant *K) {
        if (!seen_.insert(K).second) return;
        remember(K);
        if (K->getType()->isAggregateType())
            for (const Use &U : K->operands())
                if (auto *C = dyn_cast<Constant>(U.get())) rememberAll(C);
    }
    std::string stored(const Value *V) {
        auto it = memory_.find(spaceOf(V));
        return it == memory_.end() ? "" : it->second;
    }

    void visit(Instruction &I) {
        if (auto *ITP = dyn_cast<IntToPtrInst>(&I)) {
            if (!isMappedSpace(spaceOf(ITP))) return;
            const Value *x = ITP->getOperand(0);
            ConstantRange r = computeConstantRangeIncludingKnownBits(x, false, SimplifyQuery(DL, ITP));
            if (r.getUnsignedMax().getZExtValue() > lastMapped(spaceOf(ITP))) mark(ITP, "an integer at " + where(I));
        } else if (isa<GetElementPtrInst>(I) || isa<FreezeInst>(I) || isa<BitCastInst>(I)) {
            mark(&I, origin(I.getOperand(0)));
        } else if (isa<PHINode>(I) || isa<SelectInst>(I)) {
            for (const Value *op : I.operands()) mark(&I, origin(op));
        } else if (isa<LoadInst>(I) || isa<ExtractValueInst>(I)) {
            mark(&I, stored(&I));
        } else if (auto *SI = dyn_cast<StoreInst>(&I)) {
            remember(SI->getValueOperand());
            if (auto *K = dyn_cast<Constant>(SI->getValueOperand())) rememberAll(K);
        } else if (auto *IV = dyn_cast<InsertValueInst>(&I)) {
            remember(IV->getInsertedValueOperand());
        } else if (auto *CB = dyn_cast<CallBase>(&I)) {
            Function *callee = CB->getCalledFunction();
            bool direct = callee && !callee->isDeclaration() && callee->arg_size() == CB->arg_size();
            for (unsigned k = 0; k < CB->arg_size(); ++k) {
                if (direct) mark(callee->getArg(k), origin(CB->getArgOperand(k)));
                else remember(CB->getArgOperand(k));
            }
            if (direct) mark(CB, origin(callee)); // set by its returns
            else if (CB->isInlineAsm()) mark(CB, "inline assembly at " + where(I));
            else mark(CB, stored(CB));
        } else if (auto *RI = dyn_cast<ReturnInst>(&I)) {
            // Keyed by the function: what any of its returns may produce.
            const Value *v = RI->getReturnValue();
            if (!v || !isMappedSpace(spaceOf(v))) return;
            std::string why = origin(v);
            if (why.empty()) return;
            changed_ |= reach_.try_emplace(I.getFunction(), why).second;
            if (I.getFunction()->hasAddressTaken()) remember(v);
        }
    }

public:
    RangeCheck(Module &M, std::function<void(const std::string &, const std::string &)> report)
        : M(M), DL(M.getDataLayout()), report(std::move(report)) {}

    void run() {
        for (GlobalVariable &GV : M.globals())
            if (GV.hasInitializer() && !GV.getName().starts_with("llvm.")) {
                checkConstant(GV.getInitializer(), where(GV));
                rememberAll(GV.getInitializer());
            }
        for (Function &F : M)
            for (Instruction &I : instructions(F))
                for (const Use &U : I.operands())
                    if (auto *K = dyn_cast<Constant>(U.get())) checkConstant(K, where(I));
        do {
            changed_ = false;
            for (Function &F : M) {
                if (F.isDeclaration()) continue;
                // Anything may call a function whose address is taken.
                if (F.hasAddressTaken())
                    for (Argument &A : F.args()) mark(&A, stored(&A));
                for (Instruction &I : instructions(F)) visit(I);
            }
        } while (changed_);
        for (Function &F : M)
            for (Instruction &I : instructions(F)) {
                auto *C = dyn_cast<AddrSpaceCastInst>(&I);
                if (!C || spaceOf(C) != AS_GENERIC || !isMappedSpace(spaceOf(C->getOperand(0)))) continue;
                std::string why = origin(C->getOperand(0));
                if (why.empty()) continue;
                bool x = spaceOf(C->getOperand(0)) == AS_XDATA;
                report(where(I), std::string("this ") + (x ? "XDATA" : "CODE") +
                                     " pointer may be outside the generic pointer map: it can come from " + why +
                                     ". Keep it " + (x ? "__xdata" : "__code") + " or bound the address below " +
                                     (x ? "0x3f00" : "0xc000"));
            }
    }
};

} // namespace

void checkPointerRanges(Module &M, std::function<void(const std::string &, const std::string &)> report) {
    RangeCheck(M, std::move(report)).run();
}

} // namespace mcc51

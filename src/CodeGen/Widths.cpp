// Integers the selector can handle: booleans and whole bytes.
//
// A value of odd width, say i9, becomes one of the next whole byte width.
// The bits above the original width are unspecified. Operations that see
// them (right shifts, comparisons, division, extension) clear or sign-fill
// them first, the others ignore them.
#include "CodeGen/Widths.h"
#include "Program.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/PostOrderIterator.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Operator.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Local.h>

using namespace llvm;

namespace mcc51 {

namespace {

bool isOdd(const Type *T) {
    auto *I = dyn_cast<IntegerType>(T);
    return I && I->getBitWidth() != 1 && I->getBitWidth() % 8;
}

// Whether T is or contains an odd width. Pointers hide nothing.
bool hasOdd(const Type *T) {
    if (isOdd(T)) return true;
    return any_of(T->subtypes(), [](const Type *S) { return hasOdd(S); });
}

bool usesOdd(const Instruction &I) {
    return hasOdd(I.getType()) || any_of(I.operands(), [](const Use &U) { return hasOdd(U->getType()); });
}

// Operations on i1 that the selector's 0 and 1 in a byte would get wrong.
bool isBooleanArithmetic(const Instruction &I) {
    if (I.getNumOperands() == 0 || !I.getOperand(0)->getType()->isIntegerTy(1)) return false;
    if (auto *C = dyn_cast<ICmpInst>(&I)) return C->isSigned();
    return isa<BinaryOperator>(I) && !I.isBitwiseLogicOp();
}

class Widener {
public:
    explicit Widener(Function &F) : F(F) {}

    bool run() {
        if (none_of(instructions(F), [](const Instruction &I) { return usesOdd(I) || isBooleanArithmetic(I); }) &&
            !hasOdd(F.getFunctionType()))
            return true;
        if (hasOdd(F.getFunctionType())) {
            error(where(F), "unsupported integer width in the type of '" + F.getName() + "'");
            return false;
        }
        // Definitions come before uses in this order, except through phis.
        removeUnreachableBlocks(F);
        std::vector<Instruction *> work;
        for (BasicBlock *BB : ReversePostOrderTraversal<Function *>(&F))
            for (Instruction &I : *BB)
                if (usesOdd(I) || isBooleanArithmetic(I)) work.push_back(&I);
        for (Instruction *I : work)
            if (auto *P = dyn_cast<PHINode>(I); P && isOdd(P->getType()))
                wide_[P] = PHINode::Create(wideType(P->getType()), P->getNumIncomingValues(), P->getName(), P->getIterator());
        for (Instruction *I : work)
            if (!rewrite(*I)) return false;
        for (Instruction *I : work) {
            auto *P = dyn_cast<PHINode>(I);
            if (!P || !isOdd(P->getType())) continue;
            for (unsigned k = 0; k < P->getNumIncomingValues(); ++k) {
                Value *V = any(P->getIncomingValue(k), *P);
                if (!V) return false;
                cast<PHINode>(wide_[P])->addIncoming(V, P->getIncomingBlock(k));
            }
        }
        for (Instruction *I : dead_) {
            if (!I->getType()->isVoidTy()) I->replaceAllUsesWith(PoisonValue::get(I->getType()));
            I->eraseFromParent();
        }
        return true;
    }

private:
    Function &F;
    DenseMap<Value *, Value *> wide_; // odd value -> its wide form
    std::vector<Instruction *> dead_;

    static void error(const std::string &loc, const Twine &msg) { errs() << loc << ": error: " << msg << "\n"; }

    static Type *wideType(Type *T) {
        return isOdd(T) ? IntegerType::get(T->getContext(), alignTo(T->getIntegerBitWidth(), 8)) : T;
    }

    // V in a whole number of bytes, with unspecified bits above its width.
    // Null, after a report, if V is a constant without such a form.
    Value *any(Value *V, const Instruction &user) {
        Type *T = V->getType();
        if (!isOdd(T)) return V;
        Type *W = wideType(T);
        if (auto *C = dyn_cast<ConstantInt>(V)) return ConstantInt::get(W, C->getValue().zext(W->getIntegerBitWidth()));
        if (isa<PoisonValue>(V)) return PoisonValue::get(W);
        if (isa<UndefValue>(V)) return UndefValue::get(W);
        if (auto *P = dyn_cast<ConstantExpr>(V); P && P->getOpcode() == Instruction::PtrToInt)
            return ConstantExpr::getPtrToInt(P->getOperand(0), W);
        if (Value *N = wide_.lookup(V)) return N;
        error(where(user), "unsupported " + Twine(T->getIntegerBitWidth()) + "-bit integer");
        return nullptr;
    }

    // The same with the bits above the width cleared, or copies of the sign.
    Value *extended(IRBuilder<> &B, Value *V, bool isSigned, const Instruction &user) {
        Type *T = V->getType();
        Value *N = any(V, user);
        if (!N || !isOdd(T)) return N;
        unsigned n = T->getIntegerBitWidth(), w = N->getType()->getIntegerBitWidth();
        if (!isSigned) return B.CreateAnd(N, APInt::getLowBitsSet(w, n));
        return B.CreateAShr(B.CreateShl(N, w - n), w - n);
    }

    bool replace(Instruction &I, Value *N) {
        if (!N) return false;
        if (isOdd(I.getType())) wide_[&I] = N;
        else I.replaceAllUsesWith(N);
        dead_.push_back(&I);
        return true;
    }

    bool rewrite(Instruction &I) {
        IRBuilder<> B(&I);
        Type *W = wideType(I.getType());
        if (isBooleanArithmetic(I)) {
            // True is -1 when signed, so the order is the other way around.
            // A shift by one bit and a division by zero are undefined.
            Value *x = I.getOperand(0), *y = I.getOperand(1);
            if (auto *C = dyn_cast<ICmpInst>(&I))
                return replace(I, B.CreateICmp(ICmpInst::getUnsignedPredicate(C->getSwappedPredicate()), x, y));
            switch (I.getOpcode()) {
            case Instruction::Add:
            case Instruction::Sub: return replace(I, B.CreateXor(x, y));
            case Instruction::Mul: return replace(I, B.CreateAnd(x, y));
            case Instruction::URem:
            case Instruction::SRem: return replace(I, B.getFalse());
            default: return replace(I, x);
            }
        }
        if (auto *BO = dyn_cast<BinaryOperator>(&I)) {
            bool shift = BO->isShift(), low = false, isSigned = false;
            switch (BO->getOpcode()) {
            case Instruction::AShr:
            case Instruction::SDiv:
            case Instruction::SRem: isSigned = true; break;
            case Instruction::LShr:
            case Instruction::UDiv:
            case Instruction::URem: break;
            default: low = true; // the low bits only depend on low bits
            }
            Value *x = low ? any(BO->getOperand(0), I) : extended(B, BO->getOperand(0), isSigned, I);
            Value *y = low && !shift ? any(BO->getOperand(1), I) : extended(B, BO->getOperand(1), isSigned && !shift, I);
            return x && y && replace(I, B.CreateBinOp(BO->getOpcode(), x, y));
        }
        switch (I.getOpcode()) {
        case Instruction::PHI: dead_.push_back(&I); return true; // its operands follow
        case Instruction::ICmp: {
            auto &C = cast<ICmpInst>(I);
            Value *x = extended(B, C.getOperand(0), C.isSigned(), I), *y = extended(B, C.getOperand(1), C.isSigned(), I);
            return x && y && replace(I, B.CreateICmp(C.getPredicate(), x, y));
        }
        case Instruction::Select: {
            Value *t = any(I.getOperand(1), I), *f = any(I.getOperand(2), I);
            return t && f && replace(I, B.CreateSelect(I.getOperand(0), t, f));
        }
        case Instruction::Freeze: {
            Value *x = any(I.getOperand(0), I);
            return x && replace(I, B.CreateFreeze(x));
        }
        case Instruction::Trunc: {
            Value *x = any(I.getOperand(0), I);
            return x && replace(I, B.CreateTrunc(x, W));
        }
        case Instruction::ZExt:
        case Instruction::SExt: {
            bool isSigned = I.getOpcode() == Instruction::SExt;
            Value *x = extended(B, I.getOperand(0), isSigned, I);
            return x && replace(I, isSigned ? B.CreateSExt(x, W) : B.CreateZExt(x, W));
        }
        case Instruction::PtrToInt: return replace(I, B.CreatePtrToInt(I.getOperand(0), W));
        case Instruction::IntToPtr: {
            Value *x = extended(B, I.getOperand(0), false, I);
            return x && replace(I, B.CreateIntToPtr(x, W));
        }
        case Instruction::Load: {
            auto &L = cast<LoadInst>(I);
            return isOdd(L.getType()) &&
                   replace(I, B.CreateAlignedLoad(W, L.getPointerOperand(), L.getAlign(), L.isVolatile()));
        }
        case Instruction::Store: {
            auto &S = cast<StoreInst>(I);
            Value *x = any(S.getValueOperand(), I);
            return x && replace(I, B.CreateAlignedStore(x, S.getPointerOperand(), S.getAlign(), S.isVolatile()));
        }
        case Instruction::GetElementPtr:
            for (Use &U : cast<GetElementPtrInst>(I).indices()) {
                Value *x = extended(B, U, true, I);
                if (!x) return false;
                U = x;
            }
            return true;
        case Instruction::Switch: {
            auto &S = cast<SwitchInst>(I);
            Value *x = extended(B, S.getCondition(), false, I);
            if (!x) return false;
            unsigned w = x->getType()->getIntegerBitWidth();
            SwitchInst *N = B.CreateSwitch(x, S.getDefaultDest(), S.getNumCases());
            for (auto &c : S.cases()) N->addCase(B.getInt(c.getCaseValue()->getValue().zext(w)), c.getCaseSuccessor());
            dead_.push_back(&I);
            return true;
        }
        case Instruction::Call:
            if (Function *G = cast<CallInst>(I).getCalledFunction(); G && G->isIntrinsic()) {
                error(where(I), "unsupported intrinsic " + G->getName());
                return false;
            }
            [[fallthrough]];
        default:
            error(where(I), Twine("unsupported integer width in ") + I.getOpcodeName());
            return false;
        }
    }
};

} // namespace

bool widenIntegers(Function &F) { return Widener(F).run(); }

} // namespace mcc51

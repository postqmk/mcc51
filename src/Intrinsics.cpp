// Expansion of LLVM integer intrinsics into plain operations.
#include "Intrinsics.h"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/IntrinsicInst.h>

#include <vector>

using namespace llvm;

namespace mcc51 {

namespace {

// Collected first: an expansion also deletes instructions after its own.
std::vector<IntrinsicInst *> intrinsicsIn(Function &F) {
    std::vector<IntrinsicInst *> out;
    for (Instruction &I : instructions(F))
        if (auto *II = dyn_cast<IntrinsicInst>(&I)) out.push_back(II);
    return out;
}

// Replace an intrinsic that returns {value, overflow}.
void replaceOverflow(IntrinsicInst *II, Value *value, Value *overflow) {
    for (User *U : make_early_inc_range(II->users()))
        if (auto *EV = dyn_cast<ExtractValueInst>(U)) {
            EV->replaceAllUsesWith(EV->getIndices()[0] == 0 ? value : overflow);
            EV->eraseFromParent();
        }
    if (!II->use_empty()) {
        IRBuilder<> B(II);
        Value *pair = B.CreateInsertValue(PoisonValue::get(II->getType()), value, 0);
        II->replaceAllUsesWith(B.CreateInsertValue(pair, overflow, 1));
    }
    II->eraseFromParent();
}

// The number of ones in x, as a byte: pairs, nibbles, then a sum over bytes.
Value *countOnes(IRBuilder<> &B, Value *x) {
    Value *sum = B.getInt8(0);
    for (unsigned i = 0, w = x->getType()->getIntegerBitWidth(); i < w; i += 8) {
        Value *b = B.CreateTrunc(B.CreateLShr(x, i), B.getInt8Ty());
        b = B.CreateSub(b, B.CreateAnd(B.CreateLShr(b, 1), 0x55));
        b = B.CreateAdd(B.CreateAnd(b, 0x33), B.CreateAnd(B.CreateLShr(b, 2), 0x33));
        b = B.CreateAnd(B.CreateAdd(b, B.CreateLShr(b, 4)), 0x0f);
        sum = B.CreateAdd(sum, b);
    }
    return sum;
}

} // namespace

bool expandMulOverflow(Function &F) {
    bool changed = false;
    for (IntrinsicInst *II : intrinsicsIn(F)) {
        bool isSigned = II->getIntrinsicID() == Intrinsic::smul_with_overflow;
        if (!isSigned && II->getIntrinsicID() != Intrinsic::umul_with_overflow) continue;
        Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
        unsigned w = x->getType()->getIntegerBitWidth();
        IRBuilder<> B(II);
        Value *r, *o;
        if (w <= 16) {
            // The exact product fits twice the width.
            Type *T = B.getIntNTy(2 * w);
            auto ext = [&](Value *v) { return isSigned ? B.CreateSExt(v, T) : B.CreateZExt(v, T); };
            Value *p = B.CreateMul(ext(x), ext(y));
            r = B.CreateTrunc(p, x->getType());
            o = B.CreateICmpNE(ext(r), p);
        } else if (w == 32) {
            Value *a = x, *b = y;
            Value *zero = B.getInt32(0);
            if (isSigned) {
                a = B.CreateSelect(B.CreateICmpSLT(x, zero), B.CreateNeg(x), x);
                b = B.CreateSelect(B.CreateICmpSLT(y, zero), B.CreateNeg(y), y);
            }
            // a * b = al*bl + (ah*bl + al*bh << 16) unless ah and bh are both
            // nonzero. Otherwise one cross product is 0 and their sum is exact.
            Value *al = B.CreateAnd(a, 0xffff), *ah = B.CreateLShr(a, 16);
            Value *bl = B.CreateAnd(b, 0xffff), *bh = B.CreateLShr(b, 16);
            Value *low = B.CreateMul(al, bl);
            Value *cross = B.CreateAdd(B.CreateMul(ah, bl), B.CreateMul(al, bh));
            r = B.CreateAdd(low, B.CreateShl(cross, 16));
            o = B.CreateAnd(B.CreateICmpNE(ah, zero), B.CreateICmpNE(bh, zero));
            o = B.CreateOr(o, B.CreateICmpNE(B.CreateLShr(cross, 16), zero));
            o = B.CreateOr(o, B.CreateICmpULT(r, low));
            if (isSigned) {
                Value *neg = B.CreateICmpSLT(B.CreateXor(x, y), zero);
                Value *limit = B.CreateSelect(neg, B.getInt32(0x80000000), B.getInt32(0x7fffffff));
                o = B.CreateOr(o, B.CreateICmpUGT(r, limit));
                r = B.CreateSelect(neg, B.CreateNeg(r), r);
            }
        } else {
            continue; // reported as unsupported
        }
        replaceOverflow(II, r, o);
        changed = true;
    }
    return changed;
}

// Expand the remaining integer intrinsics into operations the selector
// knows: minima, saturation, overflow checks, rotates and bit counts.
bool expandIntrinsics(Function &F) {
    bool changed = false;
    for (IntrinsicInst *II : intrinsicsIn(F)) {
        IRBuilder<> B(II);
        Value *r = nullptr;
        switch (II->getIntrinsicID()) {
        case Intrinsic::umin:
            r = B.CreateSelect(B.CreateICmpULT(II->getArgOperand(0), II->getArgOperand(1)), II->getArgOperand(0),
                               II->getArgOperand(1));
            break;
        case Intrinsic::umax:
            r = B.CreateSelect(B.CreateICmpUGT(II->getArgOperand(0), II->getArgOperand(1)), II->getArgOperand(0),
                               II->getArgOperand(1));
            break;
        case Intrinsic::smin:
            r = B.CreateSelect(B.CreateICmpSLT(II->getArgOperand(0), II->getArgOperand(1)), II->getArgOperand(0),
                               II->getArgOperand(1));
            break;
        case Intrinsic::smax:
            r = B.CreateSelect(B.CreateICmpSGT(II->getArgOperand(0), II->getArgOperand(1)), II->getArgOperand(0),
                               II->getArgOperand(1));
            break;
        case Intrinsic::abs: {
            Value *x = II->getArgOperand(0);
            r = B.CreateSelect(B.CreateICmpSLT(x, ConstantInt::get(x->getType(), 0)), B.CreateNeg(x), x);
            break;
        }
        case Intrinsic::uadd_sat: {
            Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
            Value *sum = B.CreateAdd(x, y);
            r = B.CreateSelect(B.CreateICmpULT(sum, x), ConstantInt::getAllOnesValue(x->getType()), sum);
            break;
        }
        case Intrinsic::usub_sat: {
            Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
            r = B.CreateSelect(B.CreateICmpULT(x, y), ConstantInt::get(x->getType(), 0), B.CreateSub(x, y));
            break;
        }
        case Intrinsic::bswap: {
            Value *x = II->getArgOperand(0);
            unsigned bytes = x->getType()->getIntegerBitWidth() / 8;
            Value *acc = ConstantInt::get(x->getType(), 0);
            for (unsigned i = 0; i < bytes; ++i) {
                Value *byte = B.CreateAnd(B.CreateLShr(x, i * 8), 0xff);
                acc = B.CreateOr(acc, B.CreateShl(byte, (bytes - 1 - i) * 8));
            }
            r = acc;
            break;
        }
        case Intrinsic::fshl:
        case Intrinsic::fshr: {
            Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
            unsigned w = x->getType()->getIntegerBitWidth();
            auto *amt = dyn_cast<ConstantInt>(II->getArgOperand(2));
            if (!amt) {
                if (w & (w - 1)) break;
                // One shift by a single bit keeps both counts below the width.
                Value *s = B.CreateAnd(II->getArgOperand(2), w - 1), *t = B.CreateSub(ConstantInt::get(x->getType(), w - 1), s);
                r = II->getIntrinsicID() == Intrinsic::fshl
                        ? B.CreateOr(B.CreateShl(x, s), B.CreateLShr(B.CreateLShr(y, 1), t))
                        : B.CreateOr(B.CreateLShr(y, s), B.CreateShl(B.CreateShl(x, 1), t));
                break;
            }
            unsigned s = amt->getZExtValue() % w;
            if (II->getIntrinsicID() == Intrinsic::fshr) s = (w - s) % w;
            r = s == 0 ? x : B.CreateOr(B.CreateShl(x, s), B.CreateLShr(y, w - s));
            break;
        }
        case Intrinsic::uadd_with_overflow: {
            Value *x = II->getArgOperand(0), *sum = B.CreateAdd(x, II->getArgOperand(1));
            replaceOverflow(II, sum, B.CreateICmpULT(sum, x));
            changed = true;
            continue;
        }
        case Intrinsic::usub_with_overflow: {
            Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
            replaceOverflow(II, B.CreateSub(x, y), B.CreateICmpULT(x, y));
            changed = true;
            continue;
        }
        case Intrinsic::sadd_with_overflow:
        case Intrinsic::ssub_with_overflow:
        case Intrinsic::sadd_sat:
        case Intrinsic::ssub_sat: {
            Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
            Intrinsic::ID id = II->getIntrinsicID();
            bool sub = id == Intrinsic::ssub_with_overflow || id == Intrinsic::ssub_sat;
            unsigned w = x->getType()->getIntegerBitWidth();
            Value *zero = ConstantInt::get(x->getType(), 0);
            Value *v = sub ? B.CreateSub(x, y) : B.CreateAdd(x, y);
            // The result's sign is wrong: it differs from x, and y pushed it there.
            Value *o = B.CreateICmpSLT(B.CreateAnd(B.CreateXor(x, v), B.CreateXor(sub ? x : v, y)), zero);
            if (id == Intrinsic::sadd_with_overflow || id == Intrinsic::ssub_with_overflow) {
                replaceOverflow(II, v, o);
                changed = true;
                continue;
            }
            Value *limit = B.CreateSelect(B.CreateICmpSLT(x, zero),
                                          ConstantInt::get(x->getType(), APInt::getSignedMinValue(w)),
                                          ConstantInt::get(x->getType(), APInt::getSignedMaxValue(w)));
            r = B.CreateSelect(o, limit, v);
            break;
        }
        case Intrinsic::ucmp:
        case Intrinsic::scmp: {
            Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
            bool isSigned = II->getIntrinsicID() == Intrinsic::scmp;
            Type *T = II->getType();
            r = B.CreateSelect(isSigned ? B.CreateICmpSLT(x, y) : B.CreateICmpULT(x, y), ConstantInt::getAllOnesValue(T),
                               B.CreateZExt(B.CreateICmpNE(x, y), T));
            break;
        }
        case Intrinsic::ctpop:
        case Intrinsic::cttz:
        case Intrinsic::ctlz: {
            Value *x = II->getArgOperand(0);
            unsigned narrow = x->getType()->getIntegerBitWidth(), w = alignTo(narrow, 8);
            if (w != narrow) {
                // Count in whole bytes. Ones above the value stop cttz there,
                // and below it they stop ctlz.
                Type *T = B.getIntNTy(w);
                x = B.CreateZExt(x, T);
                if (II->getIntrinsicID() == Intrinsic::ctlz)
                    x = B.CreateOr(B.CreateShl(x, w - narrow), ConstantInt::get(T, (uint64_t(1) << (w - narrow)) - 1));
                else if (II->getIntrinsicID() == Intrinsic::cttz)
                    x = B.CreateOr(x, ConstantInt::get(T, uint64_t(1) << narrow));
            }
            if (II->getIntrinsicID() == Intrinsic::cttz) {
                // The bits below the lowest one.
                x = B.CreateAnd(B.CreateNot(x), B.CreateSub(x, ConstantInt::get(x->getType(), 1)));
            } else if (II->getIntrinsicID() == Intrinsic::ctlz) {
                // Copy the highest one down, leaving the leading zeros.
                for (unsigned s = 1; s < w; s *= 2) x = B.CreateOr(x, B.CreateLShr(x, s));
                x = B.CreateNot(x);
            }
            r = B.CreateZExtOrTrunc(countOnes(B, x), II->getType());
            break;
        }
        case Intrinsic::bitreverse: {
            // In whole bytes, with the value at the top.
            unsigned narrow = II->getType()->getIntegerBitWidth(), w = alignTo(narrow, 8);
            Value *x = B.CreateShl(B.CreateZExt(II->getArgOperand(0), B.getIntNTy(w)), w - narrow);
            r = ConstantInt::get(x->getType(), 0);
            for (unsigned i = 0; i < w; i += 8) {
                Value *b = B.CreateTrunc(B.CreateLShr(x, i), B.getInt8Ty());
                for (auto [s, m] : {std::pair(1u, 0x55u), std::pair(2u, 0x33u), std::pair(4u, 0x0fu)})
                    b = B.CreateOr(B.CreateAnd(B.CreateLShr(b, s), m), B.CreateShl(B.CreateAnd(b, m), s));
                r = B.CreateOr(r, B.CreateShl(B.CreateZExt(b, x->getType()), w - 8 - i));
            }
            r = B.CreateTrunc(r, II->getType());
            break;
        }
        case Intrinsic::lifetime_start:
        case Intrinsic::lifetime_end:
        case Intrinsic::assume:
        case Intrinsic::experimental_noalias_scope_decl:
        case Intrinsic::dbg_value:
        case Intrinsic::dbg_declare:
        case Intrinsic::dbg_label:
        case Intrinsic::donothing:
        case Intrinsic::sideeffect:
            II->eraseFromParent();
            changed = true;
            continue;
        case Intrinsic::expect:
        case Intrinsic::expect_with_probability:
            r = II->getArgOperand(0);
            break;
        default:
            break;
        }
        if (r) {
            II->replaceAllUsesWith(r);
            II->eraseFromParent();
            changed = true;
        }
    }
    return changed;
}

} // namespace mcc51

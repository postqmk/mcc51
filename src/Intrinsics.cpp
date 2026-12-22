// Expansion of LLVM integer intrinsics into plain operations.
#include "Intrinsics.h"
#include "Program.h"

#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/KnownBits.h>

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

// The full product of two i32 as an i64, from 32-bit products of 16-bit
// halves.
Value *wide32(IRBuilder<> &B, Value *a, Value *b) {
    Type *T = B.getInt64Ty(), *W = B.getInt32Ty();
    auto half = [&](Value *v, unsigned at) { return B.CreateZExt(B.CreateTrunc(B.CreateLShr(v, at), B.getInt16Ty()), W); };
    auto term = [&](Value *u, Value *v, unsigned at) { return B.CreateShl(B.CreateZExt(B.CreateMul(u, v), T), at); };
    Value *al = half(a, 0), *ah = half(a, 16), *bl = half(b, 0), *bh = half(b, 16);
    Value *p = B.CreateAdd(term(al, bl, 0), B.CreateAdd(term(al, bh, 16), term(ah, bl, 16)));
    return B.CreateAdd(p, term(ah, bh, 32));
}

// Whether the magnitude of an i65 fits an i64, as it does when the value
// comes from a 64-bit one.
bool fitsMagnitude(Value *v, bool isSigned, const DataLayout &DL) {
    return computeKnownBits(v, DL).isNonNegative() || (isSigned && ComputeNumSignBits(v, DL) >= 2);
}

Value *low32(IRBuilder<> &B, Value *v) { return B.CreateTrunc(v, B.getInt32Ty()); }
Value *high32(IRBuilder<> &B, Value *v) { return B.CreateTrunc(B.CreateLShr(v, 32), B.getInt32Ty()); }

// The product of two i64 modulo 2^64: the full product of the low halves,
// plus the cross products of the halves, shifted out of the way by 32 bits.
Value *product64(IRBuilder<> &B, Value *a, Value *b) {
    Value *cross = B.CreateAdd(B.CreateMul(high32(B, a), low32(B, b)), B.CreateMul(low32(B, a), high32(B, b)));
    return B.CreateAdd(wide32(B, low32(B, a), low32(B, b)), B.CreateShl(B.CreateZExt(cross, B.getInt64Ty()), 32));
}

// The exact product of two i64 as low and high halves, from a runtime
// helper: inline, the 128-bit sums take about 2 KiB per check.
std::pair<Value *, Value *> fullProduct(IRBuilder<> &B, Value *a, Value *b) {
    Function &F = *B.GetInsertBlock()->getParent();
    Type *T = B.getInt64Ty();
    FunctionCallee fn = F.getParent()->getOrInsertFunction("__mcc51_mulfull64",
                                                           FunctionType::get(T, {T, T, B.getPtrTy()}, false));
    IRBuilder<> E(&F.getEntryBlock(), F.getEntryBlock().begin());
    AllocaInst *slot = E.CreateAlloca(T, nullptr, "product.lo");
    CallInst *call = B.CreateCall(fn, {a, b, slot});
    // The verifier wants a position on calls in functions with debug info.
    DebugLoc loc = B.getCurrentDebugLocation();
    if (DISubprogram *SP = F.getSubprogram(); SP && !loc) loc = DILocation::get(F.getContext(), 0, 0, SP);
    call->setDebugLoc(loc);
    return {B.CreateLoad(T, slot), call};
}

// A plain product of more than 32 bits, modulo 2^w, from 32-bit ones: all
// four of them, or fewer when known bits show that the product fits in 64
// bits or in the low 64 bits of both factors. Null if it may need more.
Value *product(IRBuilder<> &B, Value *x, Value *y, const DataLayout &DL) {
    Type *T = B.getInt64Ty(), *X = x->getType();
    unsigned w = X->getIntegerBitWidth();
    KnownBits kx = computeKnownBits(x, DL), ky = computeKnownBits(y, DL);
    unsigned ux = w - kx.countMinLeadingZeros(), uy = w - ky.countMinLeadingZeros();
    if (ux <= 32 && uy <= 32)
        return B.CreateZExtOrTrunc(wide32(B, B.CreateTrunc(x, B.getInt32Ty()), B.CreateTrunc(y, B.getInt32Ty())), X);
    if (w <= 64)
        return B.CreateTrunc(product64(B, B.CreateZExt(x, T), B.CreateZExt(y, T)), X);
    if (ux + uy <= 64)
        return B.CreateZExt(product64(B, B.CreateTrunc(x, T), B.CreateTrunc(y, T)), X);
    // Signed widths, but a factor that is not negative needs no sign bit
    // when the other one has it.
    unsigned sx = w - ComputeNumSignBits(x, DL) + 1, sy = w - ComputeNumSignBits(y, DL) + 1;
    if (kx.isNonNegative() != ky.isNonNegative())
        kx.isNonNegative() ? sx = ux : sy = uy;
    if (sx + sy <= 64)
        return B.CreateSExt(product64(B, B.CreateTrunc(x, T), B.CreateTrunc(y, T)), X);
    return nullptr;
}

} // namespace

bool expandMulOverflow(Function &F) {
    bool changed = false;
    std::vector<IntrinsicInst *> work = intrinsicsIn(F);
    const DataLayout &DL = F.getParent()->getDataLayout();
    for (size_t k = 0; k < work.size(); ++k) {
        IntrinsicInst *II = work[k];
        bool isSigned = II->getIntrinsicID() == Intrinsic::smul_with_overflow;
        if (!isSigned && II->getIntrinsicID() != Intrinsic::umul_with_overflow) continue;
        Value *x = II->getArgOperand(0), *y = II->getArgOperand(1);
        unsigned w = x->getType()->getIntegerBitWidth();
        IRBuilder<> B(II);
        auto extend = [&](Value *v, Type *T) { return isSigned ? B.CreateSExt(v, T) : B.CreateZExt(v, T); };
        Value *r, *o;
        if (w > 16 && w < 32) {
            // Clang needs i17 for int16_t times int16_t into uint16_t.
            // Checked again as a 32-bit product, which is expanded next.
            Value *p = B.CreateIntrinsic(II->getIntrinsicID(), {B.getInt32Ty()}, {extend(x, B.getInt32Ty()), extend(y, B.getInt32Ty())});
            work.push_back(cast<IntrinsicInst>(p));
            Value *v = B.CreateExtractValue(p, 0);
            r = B.CreateTrunc(v, x->getType());
            o = B.CreateOr(B.CreateExtractValue(p, 1), B.CreateICmpNE(extend(r, B.getInt32Ty()), v));
        } else if (w <= 16) {
            // The exact product fits twice the width.
            Type *T = B.getIntNTy(2 * w);
            Value *p = B.CreateMul(extend(x, T), extend(y, T));
            r = B.CreateTrunc(p, x->getType());
            o = B.CreateICmpNE(extend(r, T), p);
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
        } else if (w <= 64 || (w == 65 && fitsMagnitude(x, isSigned, DL) && fitsMagnitude(y, isSigned, DL))) {
            // Clang needs i33 for int32_t times int32_t into uint32_t and i65
            // for int64_t times uint64_t. The optimizer forms i64 from a
            // hand-written test. The magnitudes fit an i64, and a runtime
            // helper gives their exact product as two i64 halves.
            Type *T = B.getInt64Ty(), *E = w <= 64 ? T : x->getType();
            Value *a = extend(x, E), *b = extend(y, E), *neg = B.getFalse();
            if (isSigned) {
                Value *zero = ConstantInt::get(E, 0);
                neg = B.CreateICmpSLT(B.CreateXor(a, b), zero);
                a = B.CreateSelect(B.CreateICmpSLT(a, zero), B.CreateNeg(a), a);
                b = B.CreateSelect(B.CreateICmpSLT(b, zero), B.CreateNeg(b), b);
            }
            a = B.CreateTrunc(a, T);
            b = B.CreateTrunc(b, T);
            auto [lo, hi] = fullProduct(B, a, b);
            Value *zero = B.getInt64(0);
            if (w <= 64) {
                // The largest magnitude the type holds: one more when negative.
                uint64_t max = isSigned ? (uint64_t(1) << (w - 1)) - 1 : w == 64 ? ~uint64_t(0) : (uint64_t(1) << w) - 1;
                o = B.CreateICmpNE(hi, zero);
                if (isSigned || w < 64)
                    o = B.CreateOr(o, B.CreateICmpUGT(lo, B.CreateAdd(B.getInt64(max), B.CreateZExt(neg, T))));
                r = B.CreateTrunc(B.CreateSelect(neg, B.CreateNeg(lo), lo), x->getType());
            } else {
                // i65 holds magnitudes below 2^65 unsigned, and up to 2^64
                // signed: 2^64 itself only when negative.
                Value *one = B.getInt64(1);
                if (isSigned)
                    o = B.CreateAnd(B.CreateICmpNE(hi, zero),
                                    B.CreateNot(B.CreateAnd(neg, B.CreateAnd(B.CreateICmpEQ(hi, one), B.CreateICmpEQ(lo, zero)))));
                else
                    o = B.CreateICmpUGT(hi, one);
                Value *v = B.CreateOr(B.CreateZExt(lo, E), B.CreateShl(B.CreateZExt(hi, E), 64));
                r = B.CreateSelect(neg, B.CreateNeg(v), v);
            }
        } else {
            continue; // reported as unsupported
        }
        replaceOverflow(II, r, o);
        changed = true;
    }
    // Products of more than 32 bits: from C, or from the optimizer, which
    // drops checks that always pass, from i33 or i65 products, and widens
    // some 32-bit ones.
    for (Instruction &I : make_early_inc_range(instructions(F))) {
        if (I.getOpcode() != Instruction::Mul) continue;
        unsigned w = I.getType()->getIntegerBitWidth();
        if (w <= 32 || isSparseFactor(I.getOperand(0)) || isSparseFactor(I.getOperand(1))) continue;
        IRBuilder<> B(&I);
        Value *p = product(B, I.getOperand(0), I.getOperand(1), DL);
        if (!p) continue; // reported as unsupported
        I.replaceAllUsesWith(p);
        I.eraseFromParent();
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

#include "KnownPointers.h"
#include "Target.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/EquivalenceClasses.h>
#include <llvm/ADT/SetVector.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/Analysis/ConstantFolding.h>
#include <llvm/Analysis/SimplifyQuery.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <llvm/Transforms/Utils/BasicBlockUtils.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <map>
#include <numeric>

using namespace llvm;

namespace mcc51 {

namespace {

// Offsets into an object: at, or with a step any at + n * step.
struct Place {
    int64_t at = 0, step = 0;

    static Place make(int64_t at, int64_t step) {
        if (step) at = ((at % step) + step) % step;
        return {at, step};
    }
    bool operator==(const Place &) const = default;
};

Place meet(Place a, Place b) {
    return Place::make(a.at, std::gcd(std::gcd(a.step, b.step), a.at - b.at));
}

// The objects a pointer can refer to. Null and undefined pointers are left
// out: nothing may be read or called through them.
struct Targets {
    bool unknown = false;
    std::map<const Value *, Place> objects; // globals, functions and allocas

    bool join(const Targets &o) {
        bool changed = o.unknown && !unknown;
        unknown |= o.unknown;
        for (auto &[obj, place] : o.objects) {
            auto [it, fresh] = objects.emplace(obj, place);
            if (fresh) {
                changed = true;
            } else if (Place m = meet(it->second, place); !(m == it->second)) {
                it->second = m;
                changed = true;
            }
        }
        return changed;
    }
    static Targets any() { return {true, {}}; }
};

// Something stored in an object.
struct Write {
    Place place;
    int64_t size;             // bytes, or -1 for up to the end of the object
    const Value *pointer;     // the pointer stored, or null for other data
    bool zero;                // every byte is 0
};

class PointerFlow {
public:
    explicit PointerFlow(Module &M) : M(M), DL(M.getDataLayout()) {}

    void solve() {
        for (GlobalVariable &G : M.globals()) {
            if (G.getName().starts_with("llvm.")) continue;
            if (!G.hasLocalLinkage() || G.isDeclaration() || G.hasSection() || G.isExternallyInitialized() ||
                G.getMetadata(kMDAt) || G.getMetadata(kAttrAsmRef))
                escaped_.insert(&G);
            if (G.hasInitializer()) escapeIntegers(G.getInitializer());
        }
        for (GlobalAlias &A : M.aliases()) escape(of(A.getAliasee()));
        for (Function &F : M)
            for (Instruction &I : instructions(F))
                for (Value *O : I.operands())
                    if (auto *C = dyn_cast<Constant>(O)) {
                        escapeIntegers(C);
                        if (!C->getType()->isPointerTy()) escapeAll(C); // structs and vectors
                    }
        do {
            changed_ = false;
            collectWrites();
            for (const GlobalVariable &G : M.globals())
                if (escaped_.count(&G)) escapeContents(&G, {0, 1}, 1);
            for (Function &F : M)
                for (Instruction &I : instructions(F)) visit(I);
            for (const Value *O : allocas_)
                if (escaped_.count(O)) escapeContents(O, {0, 1}, 1);
        } while (changed_);
    }

    Targets of(const Value *V) const {
        if (auto *C = dyn_cast<Constant>(V)) return ofConstant(C);
        if (auto *A = dyn_cast<Argument>(V); A && open(*A->getParent())) return Targets::any();
        auto it = values_.find(V);
        return it == values_.end() ? Targets() : it->second;
    }

    bool escaped(const Value *O) const { return escaped_.count(O); }

private:
    Module &M;
    const DataLayout &DL;
    DenseMap<const Value *, Targets> values_;
    DenseMap<const Function *, Targets> results_;
    DenseMap<const Value *, std::vector<Write>> writes_;
    // Objects that code or data outside this analysis may reach.
    SmallPtrSet<const Value *, 32> escaped_;
    SetVector<const Value *> allocas_;
    bool changed_ = false;

    // Whether something other than the calls we see may call F.
    bool open(const Function &F) const {
        return !F.hasLocalLinkage() || F.isDeclaration() || F.isVarArg() || F.hasFnAttribute(Attribute::Naked) ||
               F.hasFnAttribute(kAttrInterrupt) || F.hasFnAttribute(kAttrKeep) || F.hasFnAttribute(kAttrAsmRef) ||
               F.hasFnAttribute(kAttrAsmAddr) || escaped_.count(&F);
    }

    void escape(const Targets &T) {
        for (auto &[O, place] : T.objects) changed_ |= escaped_.insert(O).second;
    }

    void set(const Value *V, const Targets &T) { changed_ |= values_[V].join(T); }

    Targets ofConstant(const Constant *C) const {
        if (isa<ConstantPointerNull, UndefValue>(C)) return {};
        if (isa<Function, GlobalVariable>(C)) return {false, {{C, {}}}};
        if (auto *CE = dyn_cast<ConstantExpr>(C); CE && CE->getType()->isPointerTy()) {
            if (CE->isCast() && CE->getOperand(0)->getType()->isPointerTy()) return ofConstant(CE->getOperand(0));
            if (auto *G = dyn_cast<GEPOperator>(CE)) return offset(*G, ofConstant(cast<Constant>(G->getPointerOperand())));
        }
        return Targets::any();
    }

    // An address that becomes an integer, or part of a constant that is no
    // plain pointer, can come back in any form.
    void escapeIntegers(const Constant *C) {
        SmallPtrSet<const Constant *, 16> seen;
        SmallVector<const Constant *, 16> work{C};
        while (!work.empty()) {
            const Constant *K = work.pop_back_val();
            if (isa<GlobalValue>(K) || !seen.insert(K).second) continue;
            const bool lost = isa<ConstantExpr>(K) && ofConstant(K).unknown;
            const bool integer = isa<ConstantExpr>(K) && !K->getType()->isPointerTy();
            for (const Use &U : K->operands()) {
                auto *O = dyn_cast<Constant>(U.get());
                if (!O) continue;
                if ((lost || integer) && O->getType()->isPointerTy()) escape(ofConstant(O));
                work.push_back(O);
            }
        }
    }

    Targets offset(const GEPOperator &G, Targets T) const {
        SmallMapVector<Value *, APInt, 4> scales;
        const unsigned bits = DL.getIndexTypeSizeInBits(G.getType());
        APInt at(bits, 0);
        if (!G.collectOffset(DL, bits, scales, at)) return T.objects.empty() ? T : Targets::any();
        int64_t step = 0;
        // What the sum can reach at most: beyond half the address space it
        // may wrap, unless the program rules that out.
        double reach = std::abs(double(at.getSExtValue()));
        for (auto &[V, scale] : scales) {
            step = std::gcd(step, scale.getSExtValue());
            const ConstantRange R = computeConstantRangeIncludingKnownBits(V, /*ForSigned=*/true, SimplifyQuery(DL));
            reach += std::abs(double(scale.getSExtValue())) *
                     std::max(std::abs(double(R.getSignedMin().getSExtValue())), std::abs(double(R.getSignedMax().getSExtValue())));
        }
        if (step && !G.hasNoUnsignedSignedWrap() && reach >= double(int64_t(1) << (bits - 1)))
            step = std::gcd(step, int64_t(1) << bits);
        for (auto &[O, place] : T.objects)
            place = Place::make(place.at + at.getSExtValue(), std::gcd(place.step, step));
        return T;
    }

    // How a write and a read of size bytes relate.
    enum class Overlap { None, Same, Partial };
    static Overlap overlap(const Write &w, Place p, int64_t size) {
        if (w.size < 0) return Overlap::Partial;
        const int64_t step = std::gcd(w.place.step, p.step), d = p.at - w.place.at;
        if (!step) return d == 0 && w.size == size ? Overlap::Same : d < w.size && -d < size ? Overlap::Partial : Overlap::None;
        const int64_t r = ((d % step) + step) % step;
        if (r >= w.size && step - r >= size) return Overlap::None;
        return r == 0 && w.size == size && step >= size ? Overlap::Same : Overlap::Partial;
    }

    // Whether a write of zeros leaves a whole null pointer at p, if it
    // touches it at all.
    bool clears(const Write &w, const Value *O, Place p, int64_t size) const {
        if (!w.zero) return false;
        if (overlap(w, p, size) == Overlap::Same) return true;
        if (w.place.step) return false;
        if (w.place.at == 0 && w.size >= objectSize(O)) return true;
        return !p.step && w.size >= 0 && w.place.at <= p.at && p.at + size <= w.place.at + w.size;
    }

    int64_t objectSize(const Value *O) const {
        if (auto *G = dyn_cast<GlobalVariable>(O)) return int64_t(DL.getTypeAllocSize(G->getValueType()).getFixedValue());
        if (auto *A = dyn_cast<AllocaInst>(O))
            if (auto size = A->getAllocationSize(DL)) return int64_t(size->getFixedValue());
        return INT64_MAX;
    }

    // The pointer that starts at offset at in C, or null if there is none.
    const Constant *pointerAt(const Constant *C, uint64_t at) const {
        while (true) {
            Type *T = C->getType();
            if (T->isPointerTy()) return at ? nullptr : C;
            uint64_t index;
            if (auto *S = dyn_cast<StructType>(T)) {
                const StructLayout *L = DL.getStructLayout(S);
                if (at >= L->getSizeInBytes()) return nullptr;
                index = L->getElementContainingOffset(at);
                at -= L->getElementOffset(unsigned(index)).getFixedValue();
            } else if (auto *A = dyn_cast<ArrayType>(T)) {
                const uint64_t size = DL.getTypeAllocSize(A->getElementType()).getFixedValue();
                if (!size) return nullptr;
                index = at / size;
                at %= size;
                if (index >= A->getNumElements()) return nullptr;
            } else {
                return nullptr;
            }
            C = C->getAggregateElement(unsigned(index));
            if (!C) return nullptr;
        }
    }

    // Calls f with the constant pointer at each offset of p in G's initial
    // value, or with null where there is no single one.
    template <class Fn> void initial(const GlobalVariable *G, Place p, Fn f) const {
        const Constant *init = G->getInitializer();
        if (init->isNullValue() || isa<UndefValue>(init)) return;
        const int64_t size = objectSize(G);
        const int64_t width = int64_t(DL.getPointerSize(AS_PROGRAM));
        for (int64_t at = p.at; at + width <= size; at += p.step) {
            if (at >= 0) f(pointerAt(init, uint64_t(at)));
            if (!p.step) break;
        }
    }

    Targets contents(const Value *O, Place p) const {
        const int64_t size = int64_t(DL.getPointerSize(AS_PROGRAM));
        Targets out;
        auto *G = dyn_cast<GlobalVariable>(O);
        if (isa<Function>(O) || (G && !G->hasDefinitiveInitializer())) return Targets::any();
        if (escaped_.count(O) && !(G && G->isConstant())) return Targets::any();
        if (G) initial(G, p, [&](const Constant *C) { out.join(C ? ofConstant(C) : Targets::any()); });
        auto it = writes_.find(O);
        if (it == writes_.end()) return out;
        for (const Write &w : it->second) {
            const Overlap o = overlap(w, p, size);
            if (o == Overlap::None || clears(w, O, p, size)) continue;
            out.join(w.pointer && o == Overlap::Same ? of(w.pointer) : Targets::any());
        }
        return out;
    }

    // Everything at p in O becomes known outside this analysis.
    void escapeContents(const Value *O, Place p, int64_t size) {
        if (auto *G = dyn_cast<GlobalVariable>(O); G && G->hasInitializer()) {
            const int64_t width = int64_t(DL.getPointerSize(AS_PROGRAM));
            for (int64_t at = p.at - width + 1; at < p.at + size; ++at)
                initial(G, Place::make(at, p.step), [&](const Constant *C) { if (C) escape(ofConstant(C)); });
        }
        if (auto it = writes_.find(O); it != writes_.end())
            for (const Write &w : it->second)
                if (w.pointer && overlap(w, p, size) != Overlap::None) escape(of(w.pointer));
    }

    void escapeAll(const Constant *C) {
        SmallPtrSet<const Constant *, 16> seen;
        SmallVector<const Constant *, 16> work{C};
        while (!work.empty()) {
            const Constant *K = work.pop_back_val();
            if (!seen.insert(K).second) continue;
            if (K->getType()->isPointerTy()) {
                escape(ofConstant(K));
                continue;
            }
            for (const Use &U : K->operands())
                if (auto *O = dyn_cast<Constant>(U.get())) work.push_back(O);
        }
    }

    void collectWrites() {
        writes_.clear();
        auto add = [&](const Value *P, int64_t size, const Value *pointer, bool zero) {
            for (auto &[O, place] : of(P).objects) writes_[O].push_back({place, size, pointer, zero});
        };
        for (Function &F : M)
            for (Instruction &I : instructions(F)) {
                if (auto *S = dyn_cast<StoreInst>(&I)) {
                    const Value *V = S->getValueOperand();
                    auto *C = dyn_cast<Constant>(V);
                    add(S->getPointerOperand(), int64_t(DL.getTypeStoreSize(V->getType()).getFixedValue()),
                        V->getType()->isPointerTy() ? V : nullptr, C && C->isNullValue());
                } else if (auto *MI = dyn_cast<AnyMemIntrinsic>(&I)) {
                    auto *len = dyn_cast<ConstantInt>(MI->getLength());
                    auto *MS = dyn_cast<AnyMemSetInst>(&I);
                    auto *fill = MS ? dyn_cast<ConstantInt>(MS->getValue()) : nullptr;
                    add(MI->getDest(), len ? int64_t(len->getZExtValue()) : -1, nullptr, fill && fill->isZero());
                } else if (I.mayWriteToMemory() && !isa<CallBase>(I)) {
                    for (Value *O : I.operands())
                        if (O->getType()->isPointerTy()) add(O, -1, nullptr, false);
                }
            }
    }

    void visitCall(CallBase &CB) {
        const bool pointer = CB.getType()->isPointerTy();
        auto lose = [&] {
            for (Value *A : CB.args())
                if (A->getType()->isPointerTy()) escape(of(A));
            if (pointer) set(&CB, Targets::any());
        };
        if (auto *MT = dyn_cast<AnyMemTransferInst>(&CB)) {
            for (auto &[O, place] : of(MT->getSource()).objects) escapeContents(O, {0, 1}, 1);
            return;
        }
        if (isa<AnyMemSetInst>(CB)) return;
        if (auto *II = dyn_cast<IntrinsicInst>(&CB)) {
            if (!II->isAssumeLikeIntrinsic() || pointer) lose();
            return;
        }
        if (CB.isInlineAsm()) return lose();
        const Targets callee = of(CB.getCalledOperand());
        if (callee.unknown) lose();
        for (auto &[O, place] : callee.objects) {
            auto *F = dyn_cast<Function>(O);
            if (!F || open(*F) || F->getFunctionType() != CB.getFunctionType()) {
                lose();
                // The parameters no longer come from calls we understand.
                if (F) changed_ |= escaped_.insert(F).second;
                continue;
            }
            for (const Argument &A : F->args()) {
                if (!A.getType()->isPointerTy()) continue;
                const Targets T = of(CB.getArgOperand(A.getArgNo()));
                if (A.hasPassPointeeByValueCopyAttr()) {
                    escape(T);
                    set(&A, Targets::any());
                } else {
                    set(&A, T);
                }
            }
            if (pointer) set(&CB, results_.lookup(F));
        }
    }

    void visit(Instruction &I) {
        if (auto *CB = dyn_cast<CallBase>(&I)) return visitCall(*CB);
        const bool pointer = I.getType()->isPointerTy();
        switch (I.getOpcode()) {
        case Instruction::Alloca:
            allocas_.insert(&I);
            return set(&I, {false, {{&I, {}}}});
        case Instruction::GetElementPtr:
            if (!pointer) break;
            {
                const Targets base = of(I.getOperand(0)), T = offset(cast<GEPOperator>(I), base);
                if (T.unknown) escape(base);
                return set(&I, T);
            }
        case Instruction::AddrSpaceCast:
        case Instruction::BitCast:
        case Instruction::Freeze:
            if (!pointer) break;
            return set(&I, of(I.getOperand(0)));
        case Instruction::PHI:
        case Instruction::Select:
            if (!pointer) break;
            for (Value *O : I.operands())
                if (O->getType()->isPointerTy()) set(&I, of(O));
            return;
        case Instruction::ICmp:
            return;
        case Instruction::Load: {
            auto &L = cast<LoadInst>(I);
            const Targets from = of(L.getPointerOperand());
            const auto size = int64_t(DL.getTypeStoreSize(I.getType()).getFixedValue());
            if (pointer && !L.isVolatile()) {
                if (from.unknown) set(&I, Targets::any());
                for (auto &[O, place] : from.objects) {
                    const Targets T = contents(O, place);
                    // Perhaps put together from parts of other pointers.
                    if (T.unknown) escapeContents(O, place, size);
                    set(&I, T);
                }
                return;
            }
            for (auto &[O, place] : from.objects) escapeContents(O, place, size);
            if (pointer) set(&I, Targets::any());
            return;
        }
        case Instruction::Store: {
            auto &S = cast<StoreInst>(I);
            const Value *V = S.getValueOperand();
            if (!V->getType()->isPointerTy()) return;
            const Targets to = of(S.getPointerOperand());
            bool lost = to.unknown;
            for (auto &[O, place] : to.objects) lost |= escaped_.count(O) > 0;
            if (lost) escape(of(V));
            return;
        }
        case Instruction::Ret:
            if (I.getNumOperands() && I.getOperand(0)->getType()->isPointerTy()) {
                const Targets T = of(I.getOperand(0));
                changed_ |= results_[I.getFunction()].join(T);
                if (open(*I.getFunction())) escape(T);
                return;
            }
            break;
        default:
            break;
        }
        // Anything else: addresses go in and come out in unknown ways.
        for (Value *O : I.operands())
            if (O->getType()->isPointerTy()) escape(of(O));
        if (pointer) set(&I, Targets::any());
    }
};

// Replaces constant tables by numbers.
class Tables {
public:
    Tables(Module &M, const PointerFlow &flow) : M(M), DL(M.getDataLayout()), flow(flow) {}

    bool run() {
        SmallVector<GlobalValue *, 8> used;
        collectUsedGlobalVariables(M, used, false);
        collectUsedGlobalVariables(M, used, true);
        for (GlobalVariable &G : M.globals()) {
            if (!G.isConstant() || !G.hasDefinitiveInitializer() || flow.escaped(&G) || is_contained(used, &G) ||
                !isa<ConstantStruct>(G.getInitializer()) ||
                (G.getAddressSpace() != AS_CODE && G.getAddressSpace() != AS_GENERIC))
                continue;
            // An address inside the table, or in another space.
            if (any_of(G.users(), [](User *U) { return isa<ConstantExpr>(U); })) continue;
            groups_.insert(&G);
            tables_.push_back(&G);
        }
        if (groups_.empty()) return false;
        for (Function &F : M)
            for (Instruction &I : instructions(F)) check(I);
        // A group stands or falls as a whole.
        SmallPtrSet<const GlobalVariable *, 8> badGroups;
        for (const GlobalVariable *G : kept_) badGroups.insert(groups_.getLeaderValue(G));
        for (GlobalVariable &G : M.globals())
            if (groups_.contains(&G) && !badGroups.count(groups_.getLeaderValue(&G)) && read_.count(&G))
                number_.insert({&G, unsigned(number_.size()) + 1});
        if (number_.empty() || number_.size() > 255) return false;
        const auto comparisons = numberedComparisons();
        for (Read &R : reads_)
            if (number_.count(R.tables.front())) rewrite(R);
        for (ICmpInst *C : comparisons) {
            IRBuilder<> B(C);
            C->replaceAllUsesWith(B.CreateICmp(C->getPredicate(), lowByte(B, C->getOperand(0)), lowByte(B, C->getOperand(1))));
            C->eraseFromParent();
        }
        // Above the application's code, so no object has this address. The
        // low byte tells the tables from each other and from null.
        for (auto &[G, n] : number_) {
            auto *T = const_cast<GlobalVariable *>(G);
            T->replaceAllUsesWith(ConstantExpr::getIntToPtr(ConstantInt::get(Type::getInt16Ty(M.getContext()), 0xff00 + n), T->getType()));
            T->eraseFromParent();
        }
        return true;
    }

private:
    struct Read {
        LoadInst *load;
        Value *base;
        std::vector<const GlobalVariable *> tables;
        std::vector<Constant *> values; // for each table
    };

    Module &M;
    const DataLayout &DL;
    const PointerFlow &flow;
    EquivalenceClasses<const GlobalVariable *> groups_;
    SmallPtrSet<const GlobalVariable *, 8> kept_, read_;
    std::vector<const GlobalVariable *> tables_;
    std::vector<Read> reads_;
    MapVector<const GlobalVariable *, unsigned> number_;

    const GlobalVariable *table(const Value *O) const {
        auto *G = dyn_cast<GlobalVariable>(O);
        return G && groups_.contains(G) ? G : nullptr;
    }

    void keep(const Targets &T) {
        for (auto &[O, place] : T.objects)
            if (auto *G = table(O)) kept_.insert(G);
    }

    // Keep the tables V may point into, other than to their start.
    void keepInside(const Targets &T) {
        for (auto &[O, place] : T.objects)
            if (auto *G = table(O); G && !(place == Place())) kept_.insert(G);
    }

    static bool onlyAddressesLoads(const Instruction &I) {
        return all_of(I.users(), [](const User *U) {
            if (auto *G = dyn_cast<GetElementPtrInst>(U)) return onlyAddressesLoads(*G);
            return isa<LoadInst>(U);
        });
    }

    void check(Instruction &I) {
        if (auto *L = dyn_cast<LoadInst>(&I)) {
            if (!read(*L)) keep(flow.of(L->getPointerOperand()));
        } else if (auto *MT = dyn_cast<AnyMemTransferInst>(&I)) {
            keep(flow.of(MT->getSource()));
        } else if (isa<GetElementPtrInst>(I) && I.getType()->isPointerTy()) {
            if (!onlyAddressesLoads(I)) keepInside(flow.of(&I));
            return;
        } else if (isa<AddrSpaceCastInst>(I) || (isa<ICmpInst>(I) && !cast<ICmpInst>(I).isEquality())) {
            for (Value *O : I.operands())
                if (O->getType()->isPointerTy()) keep(flow.of(O));
        }
        if (I.getType()->isPointerTy()) keepInside(flow.of(&I));
    }

    // The two values a read can give, the one from fewer tables first, or
    // one value twice. Nothing if there are more.
    static std::optional<std::pair<Constant *, Constant *>> choice(ArrayRef<Constant *> values) {
        Constant *a = values.front(), *b = a;
        for (Constant *V : values)
            if (V != a) {
                if (b != a && V != b) return std::nullopt;
                b = V;
            }
        if (count(values, b) < count(values, a)) std::swap(a, b);
        return std::pair(a, b);
    }

    static bool isNullTest(const User *U) {
        auto *C = dyn_cast<ICmpInst>(U);
        return C && C->isEquality() && isa<ConstantPointerNull>(C->getOperand(1));
    }
    static bool isCallOf(const User *U, const Value *V) {
        auto *CI = dyn_cast<CallInst>(U);
        return CI && CI->getCalledOperand() == V && none_of(CI->args(), [&](const Use &A) { return A.get() == V; }) &&
               !CI->isMustTailCall();
    }

    // The functions among the values: those a call can reach.
    static std::vector<Constant *> functions(ArrayRef<Constant *> values) {
        std::vector<Constant *> out;
        copy_if(values, std::back_inserter(out), [](Constant *V) { return !V->isNullValue(); });
        return out;
    }

    // Whether L reads a table and can do without it.
    bool read(LoadInst &L) {
        Value *base = L.getPointerOperand();
        APInt at(DL.getIndexTypeSizeInBits(base->getType()), 0);
        base = base->stripAndAccumulateConstantOffsets(DL, at, true);
        const Targets T = flow.of(base);
        if (none_of(T.objects, [&](auto &o) { return table(o.first); })) return true;
        if (T.unknown || L.isVolatile() || base->getType() != L.getPointerOperandType() || !L.getType()->isSingleValueType())
            return false;
        for (auto &[O, place] : T.objects)
            if (!table(O) || !(place == Place())) return false;
        Read R{&L, base, {}, {}};
        // In the order of the program, not that of the addresses here.
        for (const GlobalVariable *G : tables_) {
            if (!T.objects.count(G)) continue;
            Constant *V = ConstantFoldLoadFromConst(const_cast<Constant *>(G->getInitializer()), L.getType(), at, DL);
            if (!V) return false;
            R.tables.push_back(G);
            R.values.push_back(V);
        }
        if (!choice(R.values)) {
            // Two functions and null: calls and tests need no more than that.
            if (!L.getType()->isPointerTy()) return false;
            const auto fs = functions(R.values);
            if (!choice(fs) || !all_of(fs, [](Constant *V) { return isa<Function>(V); })) return false;
            const bool enough = all_of(L.users(), [&](User *U) {
                return isNullTest(U) || (isCallOf(U, &L) && all_of(fs, [&](Constant *V) {
                    return cast<Function>(V)->getFunctionType() == cast<CallInst>(U)->getFunctionType();
                }));
            });
            if (!enough) return false;
        }
        for (auto *G : R.tables) {
            groups_.unionSets(R.tables.front(), G);
            read_.insert(G);
        }
        reads_.push_back(std::move(R));
        return true;
    }

    static Value *lowByte(IRBuilder<> &B, Value *P) {
        return B.CreateTrunc(B.CreatePtrToInt(P, B.getInt16Ty()), B.getInt8Ty());
    }

    // Whether base refers to a table for which the read gives V.
    Value *gives(IRBuilder<> &B, const Read &R, function_ref<bool(Constant *)> want) {
        Value *low = lowByte(B, R.base), *out = nullptr;
        for (size_t i = 0; i < R.tables.size(); ++i) {
            if (!want(R.values[i])) continue;
            Value *is = B.CreateICmpEQ(low, B.getInt8(uint8_t(number_.lookup(R.tables[i]))));
            out = out ? B.CreateOr(out, is) : is;
        }
        return out;
    }

    void rewrite(Read &R) {
        LoadInst *L = R.load;
        IRBuilder<> B(L);
        const auto fs = L->getType()->isPointerTy() ? functions(R.values) : std::vector<Constant *>();
        if (!fs.empty() && choice(fs) && all_of(fs, [](Constant *V) { return isa<Function>(V); })) {
            auto [a, b] = *choice(fs);
            SmallVector<CallInst *, 2> calls;
            for (User *U : L->users())
                if (isCallOf(U, L)) calls.push_back(cast<CallInst>(U));
            for (CallInst *CI : calls) {
                if (cast<Function>(a)->getFunctionType() != CI->getFunctionType() ||
                    cast<Function>(b)->getFunctionType() != CI->getFunctionType())
                    continue; // undefined in C; stays as it is
                split(R, CI, cast<Function>(a), cast<Function>(b));
            }
            B.SetInsertPoint(L);
            if (!L->use_empty() && all_of(L->users(), isNullTest)) {
                // Which function it is does not matter for a test.
                const auto nulls = size_t(R.values.size() - fs.size());
                Constant *null = Constant::getNullValue(L->getType());
                Value *V = b;
                if (nulls && nulls <= fs.size())
                    V = B.CreateSelect(gives(B, R, [](Constant *V) { return V->isNullValue(); }), null, b);
                else if (nulls)
                    V = B.CreateSelect(gives(B, R, [](Constant *V) { return !V->isNullValue(); }), b, null);
                L->replaceAllUsesWith(V);
            }
        }
        if (!L->use_empty()) {
            auto [a, b] = *choice(R.values);
            L->replaceAllUsesWith(a == b ? a : B.CreateSelect(gives(B, R, [a = a](Constant *V) { return V == a; }), a, b));
        }
        L->eraseFromParent();
    }

    // CI calls a or b.
    void split(const Read &R, CallInst *CI, Function *a, Function *b) {
        if (a == b) {
            CI->setCalledFunction(a);
            CI->setCallingConv(a->getCallingConv());
            return;
        }
        IRBuilder<> B(CI);
        Instruction *yes, *no;
        SplitBlockAndInsertIfThenElse(gives(B, R, [&](Constant *V) { return V == a; }), CI->getIterator(), &yes, &no);
        PHINode *phi = CI->getType()->isVoidTy() ? nullptr : PHINode::Create(CI->getType(), 2, "", CI->getIterator());
        for (auto [F, at] : {std::pair(a, yes), std::pair(b, no)}) {
            auto *N = cast<CallInst>(CI->clone());
            N->insertBefore(at->getIterator());
            N->setCalledFunction(F);
            N->setCallingConv(F->getCallingConv());
            if (phi) phi->addIncoming(N, at->getParent());
        }
        if (phi) CI->replaceAllUsesWith(phi);
        CI->eraseFromParent();
    }

    // Comparisons of pointers that hold only numbers: the low byte decides.
    SmallVector<ICmpInst *, 16> numberedComparisons() const {
        auto numbered = [&](Value *V) {
            const Targets T = flow.of(V);
            return !T.unknown && all_of(T.objects, [&](auto &o) {
                auto *G = dyn_cast<GlobalVariable>(o.first);
                return G && number_.count(G);
            });
        };
        SmallVector<ICmpInst *, 16> work;
        for (Function &F : M)
            for (Instruction &I : instructions(F))
                if (auto *C = dyn_cast<ICmpInst>(&I);
                    C && C->isEquality() && C->getOperand(0)->getType()->isPointerTy() &&
                    !(isa<Constant>(C->getOperand(0)) && isa<Constant>(C->getOperand(1))) && numbered(C->getOperand(0)) &&
                    numbered(C->getOperand(1)) &&
                    !(flow.of(C->getOperand(0)).objects.empty() && flow.of(C->getOperand(1)).objects.empty()))
                    work.push_back(C);
        return work;
    }
};

} // namespace

PreservedAnalyses KnownPointersPass::run(Module &M, ModuleAnalysisManager &) {
    // Nothing to gain without a call through a pointer.
    SmallVector<CallInst *, 16> calls;
    for (Function &F : M)
        for (Instruction &I : instructions(F))
            if (auto *CI = dyn_cast<CallInst>(&I); CI && CI->isIndirectCall()) calls.push_back(CI);
    if (calls.empty()) return PreservedAnalyses::all();

    PointerFlow flow(M);
    flow.solve();
    bool changed = false;
    for (CallInst *CI : calls) {
        const Targets T = flow.of(CI->getCalledOperand());
        if (T.unknown || T.objects.size() != 1) continue;
        auto *F = dyn_cast<Function>(const_cast<Value *>(T.objects.begin()->first));
        if (!F || F->getFunctionType() != CI->getFunctionType()) continue;
        CI->setCalledFunction(F);
        CI->setCallingConv(F->getCallingConv());
        changed = true;
    }
    changed |= Tables(M, flow).run();
    return changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
}

} // namespace mcc51

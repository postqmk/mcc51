// Inlines the calls that run most, as counted by a profile.
//
// The ordinary inliner copies a function only where that removes it, since
// flash is scarcer than time. A small function that every pass of the event
// loop calls can be worth a copy all the same, but only in the places that
// call it often. This runs after that inliner, when the blocks have the
// names that a profile knows (see Profile.h).
#include "CodeGen/Frequency.h"
#include "CodeGen/Prepare.h"
#include "Program.h"
#include "Target.h"

#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/Analysis/InlineCost.h>
#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/TargetLibraryInfo.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/Format.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include <map>
#include <memory>
#include <set>
#include <vector>

using namespace llvm;

namespace mcc51 {

namespace {

// LLVM's price of an instruction, and what it takes off for the call that
// goes away. A call is as short as most instructions here, so that is put back.
constexpr int kInstruction = 5, kCallPenalty = 25;

// What a call may add to the program for each time it runs per pass of
// main's event loop, in LLVM's units. On the RK87
// firmware 50 costs about 10 to 15 bytes of flash per 1% of scan speed;
// 85 gains another 3% for three times the bytes.
constexpr double kCostPerRun = 50;

// Runs per pass, on a call. Copies of the call keep the attribute.
constexpr const char *kRuns = "mcc51-runs";

double runsOf(const CallBase &CB) {
    double runs = 0;
    if (CB.hasFnAttr(kRuns)) CB.getFnAttr(kRuns).getValueAsString().getAsDouble(runs);
    return runs;
}

void setRuns(CallBase &CB, double runs) {
    CB.removeFnAttr(kRuns);
    CB.addFnAttr(Attribute::get(CB.getContext(), kRuns, std::to_string(runs)));
}

// Handlers and all they call. The backend gives a handler its own copy of
// what it shares with main, so inlining such a function never removes one.
std::set<const Function *> handlerFunctions(Module &M) {
    std::set<const Function *> found;
    std::vector<const Function *> work;
    for (Function &F : M)
        if (F.hasFnAttribute(kAttrInterrupt)) work.push_back(&F);
    while (!work.empty()) {
        const Function *F = work.back();
        work.pop_back();
        if (F->isDeclaration() || !found.insert(F).second) continue;
        for (const Instruction &I : instructions(*F)) {
            auto *CB = dyn_cast<CallBase>(&I);
            if (!CB || CB->isInlineAsm()) continue;
            if (const Function *G = CB->getCalledFunction()) work.push_back(G);
            else for (const Function *T : indirectTargets(M, CB->getFunctionType())) work.push_back(T);
        }
    }
    return found;
}

// Bytes beyond the first in the operations of F. LLVM counts an operation
// of any width once, but each byte takes instructions of its own here.
unsigned extraBytes(const Function &F) {
    const DataLayout &DL = F.getParent()->getDataLayout();
    unsigned bytes = 0;
    for (const Instruction &I : instructions(F)) {
        const Type *T = nullptr;
        if (isa<BinaryOperator, LoadInst, SelectInst>(I)) T = I.getType();
        else if (isa<ICmpInst, StoreInst>(I)) T = I.getOperand(0)->getType();
        else if (auto *CB = dyn_cast<CallBase>(&I); CB && !CB->isInlineAsm() && !isa<IntrinsicInst>(CB)) T = I.getType();
        if (T && T->isSized()) bytes += unsigned(std::max<uint64_t>(1, DL.getTypeStoreSize(const_cast<Type *>(T)).getFixedValue())) - 1;
    }
    return bytes;
}

// Whether inlining G brought CB in. Its calls are not followed again, so
// that recursion, which is reported later, ends here.
bool cameFrom(const CallBase &CB, const Function &G) {
    if (CB.getFunction() == &G) return true;
    for (const DILocation *L = CB.getDebugLoc(); L; L = L->getInlinedAt())
        if (L->getScope()->getSubprogram() == G.getSubprogram()) return true;
    return false;
}

// A profile can count some of its runs several times, to protect code that
// runs seldom but has to be fast. That is no reason to pay more here. What is
// in main's event loop, but in no loop inside it, runs at most once per pass,
// so a higher rate there is that weight.
double weightOf(const RunFrequencies &runs) {
    double weight = 1;
    if (!runs.passBlock) return weight;
    Function &F = *const_cast<Function *>(runs.passBlock->getParent());
    DominatorTree DT(F);
    LoopInfo LI(DT);
    for (const BasicBlock &BB : F)
        if (LI.getLoopFor(&BB) == LI.getLoopFor(runs.passBlock)) weight = std::max(weight, runs.of(BB) / runs.pass);
    return weight;
}

} // namespace

std::vector<Function *> inlineHotCalls(Module &M, const Sources &sources, const Profile &profile, bool verbose) {
    const std::set<const Function *> handlers = handlerFunctions(M);
    {
        const RunFrequencies runs = estimateFrequencies(M, sources, &profile);
        const double weight = weightOf(runs);
        for (Function &F : M)
            for (BasicBlock &BB : F) {
                // Code that the profile says nothing about is not hot.
                double n = runs.known.count(&BB) ? runs.of(BB) / runs.pass / weight : 0;
                for (Instruction &I : BB)
                    if (auto *CB = dyn_cast<CallInst>(&I); CB && !CB->isInlineAsm() && !isa<IntrinsicInst>(CB)) setRuns(*CB, n);
            }
    }

    TargetTransformInfo TTI(M.getDataLayout());
    TargetLibraryInfoImpl TLII(M.getTargetTriple());
    TargetLibraryInfo TLI(TLII);
    std::map<Function *, std::unique_ptr<AssumptionCache>> caches;
    auto cache = [&](Function &F) -> AssumptionCache & {
        auto &c = caches[&F];
        if (!c) c = std::make_unique<AssumptionCache>(F);
        return *c;
    };
    auto library = [&](Function &) -> const TargetLibraryInfo & { return TLI; };

    // What the copy costs, or none if G must stay a function.
    auto costOf = [&](CallBase &CB, Function &G) -> std::optional<double> {
        if (G.isDeclaration() || !G.hasLocalLinkage() || G.hasFnAttribute(Attribute::NoInline) ||
            G.hasFnAttribute(Attribute::Naked) || G.hasFnAttribute(Attribute::Cold) || handlers.count(&G) || cameFrom(CB, G))
            return std::nullopt;
        auto cost = getInliningCostEstimate(CB, TTI, cache, nullptr, library);
        if (!cost) return std::nullopt;
        return std::max(1, *cost + kCallPenalty) + double(kInstruction * extraBytes(G));
    };

    std::set<Function *> changed;
    for (;;) {
        // The best trade first. Each copy changes what is left to choose.
        CallBase *best = nullptr;
        double most = 1, bestRuns = 0, bestCost = 0;
        for (Function &F : M) {
            if (handlers.count(&F) || F.hasFnAttribute(Attribute::Naked)) continue;
            for (Instruction &I : instructions(F)) {
                auto *CB = dyn_cast<CallInst>(&I);
                Function *G = CB ? CB->getCalledFunction() : nullptr;
                const double runs = G ? runsOf(*CB) : 0;
                if (runs * kCostPerRun <= 1) continue;
                auto cost = costOf(*CB, *G);
                if (!cost || runs * kCostPerRun / *cost <= most) continue;
                most = runs * kCostPerRun / *cost;
                best = CB, bestRuns = runs, bestCost = *cost;
            }
        }
        if (!best) break;
        Function *F = best->getFunction(), *G = best->getCalledFunction();
        const std::string name = G->getName().str();
        double all = 0;
        for (User *U : G->users())
            if (auto *CB = dyn_cast<CallBase>(U); CB && CB->getCalledFunction() == G) all += runsOf(*CB);
        InlineFunctionInfo IFI(cache);
        if (!InlineFunction(*best, IFI, /*MergeAttributes=*/true).isSuccess()) {
            setRuns(*best, 0);
            continue;
        }
        if (verbose)
            errs() << "mcc51: inlined " << name << " in " << F->getName() << ", " << format("%.3g", bestRuns)
                   << " runs per pass at cost " << format("%.0f", bestCost) << "\n";
        // The copy now runs for this call, and the original for the others.
        const double part = std::min(1.0, bestRuns / all);
        for (CallBase *CB : IFI.InlinedCallSites) setRuns(*CB, runsOf(*CB) * part);
        for (Instruction &I : instructions(*G))
            if (auto *CB = dyn_cast<CallBase>(&I); CB && CB->hasFnAttr(kRuns)) setRuns(*CB, runsOf(*CB) * (1 - part));
        caches.clear();
        changed.insert(F);
        if (G->use_empty()) {
            changed.erase(G);
            G->eraseFromParent();
        }
    }
    std::vector<Function *> out;
    for (Function &F : M) {
        for (Instruction &I : instructions(F))
            if (auto *CB = dyn_cast<CallBase>(&I)) CB->removeFnAttr(kRuns);
        if (changed.count(&F)) out.push_back(&F);
    }
    return out;
}

} // namespace mcc51

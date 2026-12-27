#include "InlineCost.h"

#include <llvm/Analysis/AssumptionCache.h>
#include <llvm/Analysis/InlineCost.h>
#include <llvm/Analysis/TargetLibraryInfo.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>

#include <map>
#include <memory>

using namespace llvm;

namespace mcc51 {

namespace {

// LLVM's inliner takes this attribute of a call as the price of the copy.
constexpr const char *kPrice = "function-inline-cost";

// For each byte of a multiplication or division wider than one byte, which
// takes a series of MUL AB and additions, or a call with its arguments. On
// the RK87 firmware 20 to 40 give the same sizes within 90 bytes.
constexpr int kWideProduct = 30;

} // namespace

int widthCost(const Function &F) {
    const DataLayout &DL = F.getParent()->getDataLayout();
    int cost = 0;
    for (const Instruction &I : instructions(F)) {
        Type *T = nullptr;
        if (isa<BinaryOperator, LoadInst, SelectInst>(I)) T = I.getType();
        else if (isa<ICmpInst, StoreInst>(I)) T = I.getOperand(0)->getType();
        else if (auto *CB = dyn_cast<CallBase>(&I); CB && !CB->isInlineAsm() && !isa<IntrinsicInst>(CB)) T = I.getType();
        if (!T || !T->isSized()) continue;
        // Each byte takes instructions of its own.
        const int bytes = int(DL.getTypeStoreSize(T).getFixedValue());
        if (bytes < 2) continue;
        cost += kInstruction * (bytes - 1);
        switch (I.getOpcode()) {
        case Instruction::Mul: case Instruction::UDiv: case Instruction::SDiv:
        case Instruction::URem: case Instruction::SRem:
            cost += kWideProduct * bytes;
            break;
        default:
            break;
        }
    }
    return cost;
}

PreservedAnalyses PriceCallsPass::run(Function &F, FunctionAnalysisManager &) {
    TargetTransformInfo TTI(F.getParent()->getDataLayout());
    TargetLibraryInfoImpl TLII(F.getParent()->getTargetTriple());
    TargetLibraryInfo TLI(TLII);
    std::map<Function *, std::unique_ptr<AssumptionCache>> caches;
    auto cache = [&](Function &G) -> AssumptionCache & {
        auto &c = caches[&G];
        if (!c) c = std::make_unique<AssumptionCache>(G);
        return *c;
    };
    auto library = [&](Function &) -> const TargetLibraryInfo & { return TLI; };
    for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallInst>(&I);
        Function *G = CB ? CB->getCalledFunction() : nullptr;
        if (!G || G->isDeclaration()) continue;
        CB->removeFnAttr(kPrice);
        const int width = widthCost(*G);
        if (!width) continue;
        // LLVM's own estimate counts constant arguments and the last call
        // of a function, which removes it.
        if (auto cost = getInliningCostEstimate(*CB, TTI, cache, nullptr, library))
            CB->addFnAttr(Attribute::get(CB->getContext(), kPrice, std::to_string(*cost + width)));
    }
    return PreservedAnalyses::all();
}

PreservedAnalyses ForgetPricesPass::run(Module &M, ModuleAnalysisManager &) {
    for (Function &F : M)
        for (Instruction &I : instructions(F))
            if (auto *CB = dyn_cast<CallBase>(&I)) CB->removeFnAttr(kPrice);
    return PreservedAnalyses::all();
}

} // namespace mcc51

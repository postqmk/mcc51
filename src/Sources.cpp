#include "Sources.h"

#include <llvm/IR/Instructions.h>

using namespace llvm;

namespace mcc51 {

namespace {

std::string idOf(const DISubprogram *SP) {
    return SP->getFilename().str() + ":" + std::to_string(SP->getLine()) + ":" + SP->getName().str();
}

} // namespace

void Sources::collect(const Module &M) {
    for (const Function &F : M) {
        const DISubprogram *SP = F.getSubprogram();
        if (F.isDeclaration() || !SP) continue;
        SourceFunction &S = functions_[idOf(SP)];
        S.hot |= F.hasFnAttribute(Attribute::Hot);
        S.cold |= F.hasFnAttribute(Attribute::Cold);
        S.noOutline |= F.hasFnAttribute(Attribute::NoOutline);
    }
}

const SourceFunction *Sources::find(const DISubprogram *SP) const {
    if (!SP) return nullptr;
    auto [known, added] = found_.try_emplace(SP, nullptr);
    if (added)
        if (auto it = functions_.find(idOf(SP)); it != functions_.end()) known->second = &it->second;
    return known->second;
}

bool Sources::within(const Instruction &I, bool SourceFunction::*attribute) const {
    const SourceFunction *S = find(I.getFunction()->getSubprogram());
    if (S && S->*attribute) return true;
    for (const DILocation *L = I.getDebugLoc(); L; L = L->getInlinedAt())
        if ((S = find(L->getScope()->getSubprogram())) && S->*attribute) return true;
    return false;
}

} // namespace mcc51

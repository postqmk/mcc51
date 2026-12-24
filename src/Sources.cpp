#include "Sources.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Instructions.h>
#include <llvm/Support/Format.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Support/xxhash.h>

#include <set>

using namespace llvm;

namespace mcc51 {

namespace {

std::string idOf(const DISubprogram *SP) {
    return SP->getFilename().str() + ":" + std::to_string(SP->getLine()) + ":" + SP->getName().str();
}

// Positions within the function, operations, constants and callees. Not
// names of objects, or what other functions do.
std::string textOf(const Function &F, const DISubprogram *SP) {
    std::string text;
    raw_string_ostream os(text);
    for (const Instruction &I : instructions(F)) {
        if (const DebugLoc &L = I.getDebugLoc()) os << int(L.getLine()) - int(SP->getLine()) << "." << L.getCol();
        os << " " << I.getOpcodeName();
        if (auto *C = dyn_cast<CmpInst>(&I)) os << " " << CmpInst::getPredicateName(C->getPredicate());
        if (auto *CB = dyn_cast<CallBase>(&I))
            if (const Function *G = CB->getCalledFunction())
                os << " " << (G->getSubprogram() ? G->getSubprogram()->getName() : G->getName());
        for (const Value *V : I.operands())
            if (auto *C = dyn_cast<ConstantInt>(V)) os << " " << C->getValue();
        os << "\n";
    }
    return text;
}

} // namespace

void Sources::collect(const Module &M) {
    // A function in a header can differ between the units that include it.
    std::map<std::string, std::set<std::string>> texts;
    std::map<std::string, std::vector<std::string>> named; // name -> ids
    std::map<std::string, std::string> file;
    for (const Function &F : M) {
        const DISubprogram *SP = F.getSubprogram();
        if (F.isDeclaration() || !SP) continue;
        std::string id = idOf(SP);
        SourceFunction &S = functions_[id];
        if (texts[id].empty()) named[SP->getName().str()].push_back(id);
        texts[id].insert(textOf(F, SP));
        file[id] = sys::path::filename(SP->getFilename()).str();
        S.name = SP->getName().str();
        S.hot |= F.hasFnAttribute(Attribute::Hot);
        S.cold |= F.hasFnAttribute(Attribute::Cold);
        S.noOutline |= F.hasFnAttribute(Attribute::NoOutline);
    }
    for (auto &[id, S] : functions_) {
        std::string all;
        for (const std::string &t : texts[id]) all += t + "\f";
        raw_string_ostream(S.hash) << format_hex_no_prefix(xxh3_64bits(all) & 0xffffffff, 8);
        if (named[S.name].size() > 1) S.name += "@" + file[id];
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

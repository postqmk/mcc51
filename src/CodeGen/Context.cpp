#include "CodeGen/Context.h"

#include <llvm/IR/DerivedTypes.h>
#include <llvm/Support/raw_ostream.h>

#include <cctype>

using namespace llvm;

namespace mcc51 {

Context::Context(Module &M) : M(M), DL(M.getDataLayout()) {}

int Context::intern(StringRef s) {
    auto [it, fresh] = index_.try_emplace(s, int(syms_.size()));
    if (fresh) syms_.push_back(s.str());
    return it->second;
}

std::string Context::asmName(const GlobalValue &GV) const {
    std::string name = "_";
    for (char c : GV.getName()) name += (std::isalnum((unsigned char)c) || c == '_' || c == '.') ? c : '$';
    return name;
}

unsigned Context::byteSize(Type *T) const {
    if (T->isIntegerTy(1)) return 1;
    return unsigned(DL.getTypeStoreSize(T).getFixedValue());
}

void Context::error(const std::string &loc, const std::string &msg) {
    if (!quiet) errs() << loc << ": error: " << msg << "\n";
    ++errors;
}

const char *mir::physName(Phys p) {
    static const char *names[] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "a", "b", "dpl", "dph", "c"};
    return names[p];
}

} // namespace mcc51

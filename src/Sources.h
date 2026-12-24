// The functions of the source code, by which code can be named and hinted
// at after inlining. Debug locations lead from an instruction to them.
#pragma once

#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/Module.h>

#include <map>
#include <string>
#include <vector>

namespace mcc51 {

struct SourceFunction {
    std::string name; // name@file if several functions share it
    std::string hash; // of its code as the frontend left it
    bool hot = false, cold = false, noOutline = false; // attributes
};

class Sources {
public:
    // Read the functions of a program that has not been optimized yet.
    void collect(const llvm::Module &M);
    // The function that SP describes, or null. Works on copies of the module.
    const SourceFunction *find(const llvm::DISubprogram *SP) const;
    const std::map<std::string, SourceFunction> &all() const { return functions_; }

    // Whether I, or a call that inlining brought it in by, is in a function
    // that has this attribute.
    bool within(const llvm::Instruction &I, bool SourceFunction::*attribute) const;

private:
    std::map<std::string, SourceFunction> functions_; // by file, line and name
    mutable std::map<const llvm::DISubprogram *, const SourceFunction *> found_;
};

} // namespace mcc51

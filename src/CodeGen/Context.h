// State shared by the MCS-51 code generator phases.
#pragma once

#include "CodeGen/MIR.h"
#include "Target.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/StringMap.h>
#include <llvm/IR/Module.h>

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace mcc51 {

// Where a global variable lives.
struct GlobalPlace {
    enum Kind : uint8_t { Code, Xram, Data, Idata, Sfr, Bit } kind = Xram;
    bool absolute = false;
    bool generic = false;     // addressed through generic (AS0) pointers
    bool initialized = false; // has a nonzero initializer
    bool frame = false;       // in its function's XRAM frame, at offset addr
    uint32_t addr = 0;        // absolute address, or that in XRAM or, once allocated, IRAM
    unsigned size = 0;
    // An XRAM object of 2 to 256 bytes that does not cross a multiple of 256:
    // all its bytes have the same high address byte.
    bool onePage() const {
        return kind == Xram && !frame && size > 1 && addr / 256 == (addr + size - 1) / 256;
    }
    int sym = -1;
    std::string unit;
};

class Context {
public:
    explicit Context(llvm::Module &M);

    llvm::Module &M;
    const llvm::DataLayout &DL;
    const CpuProfile *cpu = &kCpuProfiles[0]; // extensions code may use

    int intern(llvm::StringRef s);
    const std::string &sym(int i) const { return syms_[i]; }
    // Assembler spelling of a global value: _name, with invalid characters replaced.
    std::string asmName(const llvm::GlobalValue &GV) const;

    std::map<const llvm::GlobalVariable *, GlobalPlace> globals;
    std::set<const llvm::Function *> accArg;
    mir::Phys argumentReg(const llvm::Function *F, unsigned byte) const {
        return accArg.count(F) ? mir::A : mir::kArgRegs[byte];
    }
    int funcSym(const llvm::Function *F) { return intern(asmName(*F)); }

    // Runtime helpers used by generated code (emitted into the program module).
    std::optional<bool> useMaskTable;
    std::set<std::string> helpers;
    int helper(const std::string &name) {
        helpers.insert(name);
        return intern(name);
    }

    unsigned byteSize(llvm::Type *T) const;

    // Call and jump sites emitted in the 2 KiB page forms (acall, ajmp),
    // keyed by function symbol and emitter line; chosen by link feedback.
    std::set<std::pair<std::string, int>> shortSites;

    unsigned errors = 0;
    bool quiet = false; // count errors without printing them (trial layouts)
    void error(const std::string &loc, const std::string &msg);

private:
    std::vector<std::string> syms_;
    llvm::StringMap<int> index_;
};

} // namespace mcc51

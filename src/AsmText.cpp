// How inline assembly refers to a C symbol. See AsmText.h.
#include "AsmText.h"

#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringSwitch.h>

#include <cctype>

using namespace llvm;

namespace mcc51 {

namespace {

bool isPart(char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '$' || c == '.'; }

bool mentions(StringRef text, StringRef symbol) {
    for (size_t at = text.find(symbol); at != StringRef::npos; at = text.find(symbol, at + 1)) {
        size_t end = at + symbol.size();
        if ((at == 0 || !isPart(text[at - 1])) && (end == text.size() || !isPart(text[end]))) return true;
    }
    return false;
}

} // namespace

AsmUse asmUse(StringRef text, StringRef symbol) {
    AsmUse use;
    SmallVector<StringRef, 16> lines;
    text.split(lines, '\n');
    for (StringRef line : lines) {
        line = line.split(';').first.trim();
        if (!mentions(line, symbol)) continue;
        // Labels, then the instruction, then its operands.
        for (;;) {
            size_t n = line.find_if_not(isPart);
            if (n == 0 || n == StringRef::npos || line[n] != ':') break;
            line = line.substr(n).ltrim(':').ltrim();
        }
        if (!mentions(line, symbol)) continue; // the label itself
        size_t n = line.find_if([](char c) { return std::isspace((unsigned char)c); });
        std::string op = line.substr(0, n).lower();
        StringRef operands = line.substr(n).trim();
        if (op == ".globl" || op == ".global") continue;
        // A branch names its target last. In any other place, or as part
        // of an expression, the symbol is a value.
        size_t comma = operands.rfind(',');
        StringRef target = comma == StringRef::npos ? operands : operands.substr(comma + 1).trim();
        StringRef rest = comma == StringRef::npos ? StringRef() : operands.substr(0, comma);
        bool call = op == "lcall" || op == "acall" || op == "call";
        bool jump = StringSwitch<bool>(op)
                        .Cases({"ljmp", "ajmp", "sjmp", "jmp", "jz", "jnz", "jc", "jnc"}, true)
                        .Cases({"jb", "jnb", "jbc", "cjne", "djnz"}, true)
                        .Default(false);
        if ((call || jump) && target == symbol && !mentions(rest, symbol)) (call ? use.call : use.jump) = true;
        else use.address = true;
    }
    return use;
}

} // namespace mcc51

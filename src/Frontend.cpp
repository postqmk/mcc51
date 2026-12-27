// mcc51 frontend. See Frontend.h.
#include "Frontend.h"
#include "Config.h"
#include "Paths.h"
#include "Target.h"
#include "Util.h"

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DynamicRecursiveASTVisitor.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/DiagnosticIDs.h>
#include <clang/Basic/DiagnosticOptions.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/CompilerInvocation.h>
#include <clang/Frontend/MultiplexConsumer.h>
#include <clang/Frontend/TextDiagnosticBuffer.h>
#include <clang/CodeGen/CodeGenAction.h>
#include <clang/Frontend/FrontendActions.h>
#include <clang/Frontend/FrontendOptions.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Metadata.h>
#include <llvm/IR/Module.h>

#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>

#include <cctype>

namespace mcc51 {

namespace {

bool isIdentStart(char c) { return std::isalpha((unsigned char)c) || c == '_' || c == '$'; }
bool isIdentChar(char c) { return std::isalnum((unsigned char)c) || c == '_' || c == '$'; }

std::string escapeAsm(const std::string &line) {
    std::string out;
    for (char c : line) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    return out;
}

// Position of the next character that is not horizontal or vertical space.
size_t skipSpace(const std::string &s, size_t i) {
    while (i < s.size() && std::isspace((unsigned char)s[i])) ++i;
    return i;
}

} // namespace

bool adaptPreprocessed(const std::string &in, std::string &out, std::string &error) {
    out.clear();
    out.reserve(in.size() + in.size() / 16);
    int depth = 0;
    unsigned line = 1;
    size_t i = 0;
    bool lineStart = true;
    auto fail = [&](const std::string &msg) {
        error = "preprocessed line " + std::to_string(line) + ": " + msg;
        return false;
    };
    while (i < in.size()) {
        char c = in[i];
        if (lineStart) {
            size_t j = i;
            while (j < in.size() && (in[j] == ' ' || in[j] == '\t')) ++j;
            if (j < in.size() && in[j] == '#') {
                // Line marker or pragma: copy the whole line unchanged.
                size_t end = in.find('\n', j);
                if (end == std::string::npos) end = in.size();
                out.append(in, i, end - i);
                i = end;
                continue;
            }
        }
        lineStart = false;
        if (c == '\n') {
            out += c;
            ++line;
            ++i;
            lineStart = true;
            continue;
        }
        if (c == '"' || c == '\'') {
            size_t j = i + 1;
            while (j < in.size() && in[j] != c) {
                if (in[j] == '\\') ++j;
                if (j < in.size() && in[j] == '\n') return fail("unterminated literal");
                ++j;
            }
            if (j >= in.size()) return fail("unterminated literal");
            out.append(in, i, j + 1 - i);
            i = j + 1;
            continue;
        }
        if (std::isdigit((unsigned char)c)) {
            // pp-number: keep suffixes, exponents and C23 digit separators
            // (1'000) together. Only a quote that follows an identifier
            // starts a character literal (u8'x').
            size_t j = i;
            while (j < in.size() && (isIdentChar(in[j]) || in[j] == '.' ||
                                     (in[j] == '\'' && j + 1 < in.size() && isIdentChar(in[j + 1])) ||
                                     ((in[j] == '+' || in[j] == '-') && j > i &&
                                      std::strchr("eEpP", in[j - 1]))))
                ++j;
            out.append(in, i, j - i);
            i = j;
            continue;
        }
        if (isIdentStart(c)) {
            size_t j = i;
            while (j < in.size() && isIdentChar(in[j])) ++j;
            std::string id = in.substr(i, j - i);
            if (id == "__asm") {
                size_t k = skipSpace(in, j);
                bool gnu = k < in.size() && in[k] == '(';
                if (!gnu && k < in.size() && isIdentStart(in[k])) {
                    size_t e = k;
                    while (e < in.size() && isIdentChar(in[e])) ++e;
                    std::string next = in.substr(k, e - k);
                    gnu = next == "volatile" || next == "__volatile__" || next == "__volatile" ||
                          next == "goto" || next == "inline";
                }
                if (gnu) {
                    out += id;
                    i = j;
                    continue;
                }
                // SDCC block: find the matching __endasm token.
                size_t end = j;
                for (;;) {
                    end = in.find("__endasm", end);
                    if (end == std::string::npos) return fail("__asm without __endasm");
                    bool startOk = !isIdentChar(in[end - 1]);
                    bool endOk = end + 8 >= in.size() || !isIdentChar(in[end + 8]);
                    if (startOk && endOk) break;
                    end += 8;
                }
                std::string body = in.substr(j, end - j);
                out += "__asm__ volatile(";
                size_t p = 0;
                bool first = true;
                while (p <= body.size()) {
                    size_t nl = body.find('\n', p);
                    std::string seg = body.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
                    if (!first) out += '\n';
                    size_t ns = seg.find_first_not_of(" \t");
                    if (ns != std::string::npos && seg[ns] == '#') {
                        out += seg; // line marker inside the block
                    } else if (ns != std::string::npos) {
                        out += "\"" + escapeAsm(seg) + "\\n\"";
                    }
                    first = false;
                    if (nl == std::string::npos) break;
                    ++line;
                    p = nl + 1;
                }
                out += " \"\")";
                i = end + 8;
                continue;
            }
            if (id == "__critical") {
                if (depth == 0) {
                    // Clang refuses nothrow on a statement. Should the brace
                    // count ever be wrong, a block then fails to compile
                    // instead of silently losing its critical section.
                    out += "__attribute__((annotate(\"mcc51.critical\"), nothrow))";
                    i = j;
                    continue;
                }
                size_t k = j;
                while (k < in.size() && std::isspace((unsigned char)in[k])) {
                    if (in[k] == '\n') ++line;
                    ++k;
                }
                if (k >= in.size() || in[k] != '{')
                    return fail("__critical must precede a compound statement");
                // Keep the newlines between the keyword and the brace.
                for (size_t n = j; n < k; ++n)
                    if (in[n] == '\n') out += '\n';
                out += "{ unsigned char __mcc51_ea __attribute__((cleanup(__mcc51_critical_exit))) = "
                       "__mcc51_critical_enter();";
                ++depth;
                i = k + 1;
                continue;
            }
            out += id;
            i = j;
            continue;
        }
        if (c == '{') ++depth;
        if (c == '}' && --depth < 0) return fail("unbalanced '}'");
        out += c;
        ++i;
    }
    return true;
}

std::vector<std::string> dialectArgs() {
    std::string runtimeInclude = runtimeIncludeDir();
    std::string clangInclude = builtinIncludeDir();
    return {
        "-triple", "avr",
        "-std=gnu2y",
        "-ffreestanding",
        "-fno-signed-char",
        "-fshort-enums",
        "-fno-common",
        "-Wno-gcc-compat",
        // int has 16 bits here, so ported code may shift by its width or more.
        // The result is undefined and the optimizer deletes what uses it.
        "-Werror=shift-count-overflow",
        "-nostdsysteminc",
        "-nobuiltininc",
        "-internal-isystem", runtimeInclude,
        "-internal-isystem", clangInclude,
        // The AVR triple is a bootstrap configuration for type sizes only.
        "-U__AVR", "-U__AVR__", "-UAVR", "-U__AVR_2_BYTE_PC__", "-U__AVR_ARCH__",
        "-U__BUILTIN_AVR_CLI", "-U__BUILTIN_AVR_NOP", "-U__BUILTIN_AVR_SEI",
        "-U__BUILTIN_AVR_SLEEP", "-U__BUILTIN_AVR_SWAP", "-U__BUILTIN_AVR_WDR",
        "-U__ELF__",
        "-include", "mcc51/dialect.h",
    };
}

namespace {

// Clang accepts assembly that the backend has no use for: operands, which
// would leave the outputs without a value, and blocks outside functions,
// which would be missing from the program.
class AsmCheck : public clang::ASTConsumer, public clang::DynamicRecursiveASTVisitor {
public:
    explicit AsmCheck(clang::DiagnosticsEngine &diags) : diags(diags) {}

    void HandleTranslationUnit(clang::ASTContext &ctx) override { TraverseDecl(ctx.getTranslationUnitDecl()); }

    bool VisitGCCAsmStmt(clang::GCCAsmStmt *S) override {
        if (S->getNumOutputs() || S->getNumInputs() || S->getNumLabels())
            diags.Report(S->getAsmLoc(), diags.getCustomDiagID(clang::DiagnosticsEngine::Error,
                "inline assembly cannot have operands; use the assembly names of C objects, such as '_x' for 'x'"));
        return true;
    }

    bool VisitFileScopeAsmDecl(clang::FileScopeAsmDecl *D) override {
        diags.Report(D->getAsmLoc(), diags.getCustomDiagID(clang::DiagnosticsEngine::Error,
            "assembly outside a function is not supported; use a naked function"));
        return true;
    }

private:
    clang::DiagnosticsEngine &diags;
};

class EmitAction : public clang::EmitBCAction {
protected:
    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &CI, llvm::StringRef file) override {
        std::vector<std::unique_ptr<clang::ASTConsumer>> all;
        all.push_back(std::make_unique<AsmCheck>(CI.getDiagnostics())); // before code generation
        all.push_back(clang::EmitBCAction::CreateASTConsumer(CI, file));
        if (!all.back()) return nullptr;
        return std::make_unique<clang::MultiplexConsumer>(std::move(all));
    }
};

// Run Clang's frontend in-process, as clang -cc1 would. args[0] is "-cc1".
int runClang(const std::vector<std::string> &args, bool verbose) {
    if (supportDir().empty()) {
        llvm::errs() << "mcc51: cannot find lib/mcc51 beside the executable\n";
        return 1;
    }
    if (verbose) {
        llvm::errs() << "clang";
        for (auto &a : args) llvm::errs() << " " << a;
        llvm::errs() << "\n";
    }
    std::vector<const char *> argv;
    for (size_t i = 1; i < args.size(); ++i) argv.push_back(args[i].c_str());
    auto instance = std::make_unique<clang::CompilerInstance>();
    // Buffer argument diagnostics until the instance's own engine exists.
    clang::DiagnosticOptions argOpts;
    auto *buffer = new clang::TextDiagnosticBuffer;
    clang::DiagnosticsEngine argDiags(clang::DiagnosticIDs::create(), argOpts, buffer);
    bool ok = clang::CompilerInvocation::CreateFromArgs(instance->getInvocation(), argv, argDiags, "mcc51");
    instance->createVirtualFileSystem();
    instance->createDiagnostics();
    if (!instance->hasDiagnostics()) return 1;
    buffer->FlushDiagnostics(instance->getDiagnostics());
    if (!ok || instance->getDiagnostics().hasErrorOccurred())
        return 1;
    // Only the two actions mcc51 asks for; this keeps the rest of Clang's
    // frontend tools (the static analyzer among them) out of the binary.
    std::unique_ptr<clang::FrontendAction> action;
    switch (instance->getFrontendOpts().ProgramAction) {
    case clang::frontend::PrintPreprocessedInput:
        action = std::make_unique<clang::PrintPreprocessedAction>();
        break;
    case clang::frontend::EmitBC:
        action = std::make_unique<EmitAction>();
        break;
    default:
        llvm::errs() << "mcc51: internal error: unexpected Clang action\n";
        return 1;
    }
    ok = instance->ExecuteAction(*action);
    return ok ? 0 : 1;
}

} // namespace

// Mark the unit as compiled through this frontend, so that link can refuse
// bitcode that did not pass through the dialect adapter and its checks.
static bool stampBitcode(const std::string &path, const std::string &source) {
    auto buf = llvm::MemoryBuffer::getFile(path);
    if (!buf) {
        llvm::errs() << "mcc51: cannot read " << path << "\n";
        return false;
    }
    llvm::LLVMContext ctx;
    auto mod = llvm::parseBitcodeFile((*buf)->getMemBufferRef(), ctx);
    if (!mod) {
        llvm::errs() << "mcc51: " << path << ": " << llvm::toString(mod.takeError()) << "\n";
        return false;
    }
    llvm::NamedMDNode *md = (*mod)->getOrInsertNamedMetadata(kMDFrontend);
    md->clearOperands();
    md->addOperand(llvm::MDNode::get(ctx, {llvm::MDString::get(ctx, "mcc51 " MCC51_VERSION),
                                           llvm::MDString::get(ctx, source)}));
    std::error_code ec;
    llvm::raw_fd_ostream os(path, ec, llvm::sys::fs::OF_None);
    if (ec) {
        llvm::errs() << "mcc51: cannot write " << path << ": " << ec.message() << "\n";
        return false;
    }
    llvm::WriteBitcodeToFile(**mod, os);
    return true;
}

int compile(const CompileOptions &opts) {
    TempFile pre("mcc51-pre", "i"), adapted("mcc51-adapted", "i");
    if (!pre.ok() || !adapted.ok()) return 1;

    std::vector<std::string> args = {"-cc1", "-E"};
    auto dialect = dialectArgs();
    args.insert(args.end(), dialect.begin(), dialect.end());
    args.insert(args.end(), opts.cppArgs.begin(), opts.cppArgs.end());
    if (!opts.depFile.empty()) {
        args.push_back("-dependency-file");
        args.push_back(opts.depFile);
        if (opts.depTargets.empty()) {
            args.push_back("-MT");
            args.push_back(opts.output);
        }
        for (auto &t : opts.depTargets) {
            args.push_back("-MT");
            args.push_back(t);
        }
        if (opts.depPhony) args.push_back("-MP");
    }
    args.push_back("-o");
    args.push_back(pre.path());
    args.push_back(opts.input);
    if (int rc = runClang(args, opts.verbose)) return rc;

    auto buf = llvm::MemoryBuffer::getFile(pre.path());
    if (!buf) {
        llvm::errs() << "mcc51: cannot read preprocessed output\n";
        return 1;
    }
    std::string text, error;
    if (!adaptPreprocessed((*buf)->getBuffer().str(), text, error)) {
        llvm::errs() << opts.input << ": error: " << error << "\n";
        return 1;
    }
    std::string target = opts.preprocessOnly ? opts.output : adapted.path();
    if (!writeFile(target.empty() ? "-" : target, text)) return 1;
    if (opts.preprocessOnly) return 0;

    args = {"-cc1", "-emit-llvm-bc", "-O1", "-disable-llvm-passes",
            "-debug-info-kind=line-tables-only", "-x", "cpp-output"};
    for (size_t k = 0; k < dialect.size(); ++k) {
        // Only the code generation options matter for preprocessed input.
        const std::string &a = dialect[k];
        if (a == "-triple" || a == "-internal-isystem" || a == "-include") {
            if (a == "-triple") {
                args.push_back(a);
                args.push_back(dialect[k + 1]);
            }
            ++k;
            continue;
        }
        if (a.rfind("-U", 0) == 0 || a.rfind("-nost", 0) == 0 || a == "-nobuiltininc") continue;
        args.push_back(a);
    }
    args.insert(args.end(), opts.ccArgs.begin(), opts.ccArgs.end());
    args.push_back("-main-file-name");
    args.push_back(std::string(llvm::sys::path::filename(opts.input)));
    args.push_back("-o");
    args.push_back(opts.output);
    args.push_back(adapted.path());
    if (int rc = runClang(args, opts.verbose)) return rc;
    return stampBitcode(opts.output, opts.input) ? 0 : 1;
}

} // namespace mcc51

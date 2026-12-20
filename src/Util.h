// Small helpers shared by mcc51 components.
#pragma once

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>

#include <string>

namespace mcc51 {

// A temporary file removed on destruction.
class TempFile {
public:
    TempFile(const char *prefix, const char *suffix) {
        if (auto ec = llvm::sys::fs::createTemporaryFile(prefix, suffix, path_))
            llvm::errs() << "mcc51: cannot create temporary file: " << ec.message() << "\n";
        else
            ok_ = true;
    }
    ~TempFile() {
        if (ok_ && !keep_) llvm::sys::fs::remove(path_);
    }
    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;
    bool ok() const { return ok_; }
    std::string path() const { return std::string(path_.str()); }
    void keep() { keep_ = true; }

private:
    llvm::SmallString<128> path_;
    bool ok_ = false, keep_ = false;
};

inline bool writeFile(const std::string &path, llvm::StringRef text) {
    std::error_code ec;
    llvm::raw_fd_ostream os(path, ec, llvm::sys::fs::OF_None);
    if (ec) {
        llvm::errs() << "mcc51: cannot write " << path << ": " << ec.message() << "\n";
        return false;
    }
    os << text;
    return true;
}

} // namespace mcc51

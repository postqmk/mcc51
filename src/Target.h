// SH68F90 / MCS-51 target constants shared by the IR and code generator.
// Keep in sync with runtime/include/mcc51/dialect.h and docs/ABI.md.
#pragma once

#include <cstdint>

namespace mcc51 {

enum AddrSpace : unsigned {
    AS_GENERIC = 0, // 16-bit software map over CODE and XDATA
    AS_PROGRAM = 1, // functions (Clang's AVR program space)
    AS_XDATA = 20,
    AS_CODE = 21,
    AS_IDATA = 22,
    AS_DATA = 23,
    AS_SFR = 24,
    AS_BIT = 25,
    AS_PDATA = 26, // unsupported
};

// Generic pointer map (docs/PLAN.md):
//   0x0000        null
//   0x0001-0xBFFF CODE at the same address
//   0xC000-0xFEFF XDATA at g - 0xC000 (0xC000 itself is one past CODE)
//   0xFF00-0xFFFF reserved
constexpr uint16_t kGenericXdataBase = 0xC000;
constexpr uint16_t kGenericCodeEnd = 0xC000;  // exclusive
constexpr uint16_t kGenericXdataEnd = 0xFF00; // exclusive

inline const char *addrSpaceName(unsigned as) {
    switch (as) {
    case AS_GENERIC: return "generic";
    case AS_PROGRAM: return "program";
    case AS_XDATA: return "__xdata";
    case AS_CODE: return "__code";
    case AS_IDATA: return "__idata";
    case AS_DATA: return "__data";
    case AS_SFR: return "__sfr";
    case AS_BIT: return "__bit";
    case AS_PDATA: return "__pdata";
    default: return "unknown";
    }
}

inline bool isKnownAddrSpace(unsigned as) {
    return as == AS_GENERIC || as == AS_PROGRAM || (as >= AS_XDATA && as <= AS_BIT);
}

// Metadata and attribute names attached during unit normalization.
constexpr const char *kMDUnit = "mcc51.unit";       // !{!"quantum/keyboard"}
constexpr const char *kMDAt = "mcc51.at";           // !{i32 addr}
constexpr const char *kRuntimeAttr = "mcc51-runtime"; // function attribute: defined by the runtime
constexpr const char *kMDCName = "mcc51.cname";     // !{!"name"} original C name
constexpr const char *kMDUnits = "mcc51.units";     // named: per-unit records
constexpr const char *kMDFrontend = "mcc51.frontend"; // named: !{!"mcc51 0.1", !"source.c"} from mcc51 -c
constexpr const char *kAttrInterrupt = "mcc51-interrupt";
constexpr const char *kAttrUsing = "mcc51-using";
constexpr const char *kAttrCritical = "mcc51-critical";
constexpr const char *kAttrAsmRef = "mcc51-asm-ref"; // referenced from inline asm
constexpr const char *kAttrAsmAddr = "mcc51-asm-addr"; // address taken by inline asm
constexpr const char *kAttrKeep = "mcc51-keep";       // --keep-function
constexpr const char *kAttrCloneOf = "mcc51-clone-of";   // per-interrupt copy of this function
constexpr const char *kAttrCloneFor = "mcc51-clone-for"; // ... made for this handler

// Runtime hooks recognised by name. Declared in mcc51/dialect.h.
constexpr const char *kCriticalEnter = "__mcc51_critical_enter";
constexpr const char *kCriticalExit = "__mcc51_critical_exit";
constexpr const char *kCriticalRestore = "__mcc51_critical_restore";

} // namespace mcc51

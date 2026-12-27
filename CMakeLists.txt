cmake_minimum_required(VERSION 3.24)
project(mcc51 VERSION 0.3.3 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
include(GNUInstallDirs)

# LLVM's C++ API is stable within a major release. Output is tested
# against one release; other patch releases build with a warning.
set(MCC51_LLVM_MAJOR 23)
set(MCC51_LLVM_TESTED 23.1.7)
find_package(LLVM REQUIRED CONFIG)
if(NOT LLVM_VERSION_MAJOR EQUAL MCC51_LLVM_MAJOR)
  message(FATAL_ERROR "mcc51 needs LLVM ${MCC51_LLVM_MAJOR}, found ${LLVM_PACKAGE_VERSION}")
endif()
if(NOT LLVM_PACKAGE_VERSION VERSION_EQUAL MCC51_LLVM_TESTED)
  message(WARNING "mcc51 is tested with LLVM ${MCC51_LLVM_TESTED}, building with ${LLVM_PACKAGE_VERSION}")
endif()
find_package(Clang REQUIRED CONFIG HINTS ${LLVM_DIR}/../clang ${LLVM_LIBRARY_DIR}/cmake/clang)

# Clang's freestanding headers (stddef.h, stdint.h, ...), shipped with mcc51.
find_path(MCC51_CLANG_BUILTIN_DIR stddef.h
  PATHS ${LLVM_LIBRARY_DIR}/clang/${LLVM_VERSION_MAJOR}/include
        ${CLANG_INSTALL_PREFIX}/lib/clang/${LLVM_VERSION_MAJOR}/include
  NO_DEFAULT_PATH REQUIRED)
set(MCC51_CLANG_BUILTIN_HEADERS
  float.h iso646.h limits.h stdalign.h stdarg.h stdatomic.h stdbool.h stdckdint.h
  stdcountof.h stddefer.h stddef.h stdint.h stdnoreturn.h varargs.h)
file(GLOB _builtin_parts RELATIVE ${MCC51_CLANG_BUILTIN_DIR}
  ${MCC51_CLANG_BUILTIN_DIR}/__stdarg_*.h ${MCC51_CLANG_BUILTIN_DIR}/__stddef_*.h)
list(APPEND MCC51_CLANG_BUILTIN_HEADERS ${_builtin_parts})
list(FILTER MCC51_CLANG_BUILTIN_HEADERS EXCLUDE REGEX "^$")

# SDCC's assembler and linker. mcc51 looks for them at run time beside
# itself, then at these paths, then on PATH. The tests also run s51 and sdcc.
find_program(MCC51_SDAS sdas8051)
find_program(MCC51_SDLD sdld)
find_program(MCC51_S51 s51)
find_program(MCC51_SDCC sdcc)
foreach(tool MCC51_SDAS MCC51_SDLD)
  if(NOT ${tool})
    set(${tool} "")
  endif()
endforeach()

option(MCC51_STATIC "Link LLVM, Clang and the C++ runtime statically" OFF)
set(MCC51_BUNDLE_TOOLS "" CACHE PATH "Directory with sdas8051 and sdld to install into lib/mcc51/bin")

separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-rtti)

configure_file(src/Config.h.in ${CMAKE_BINARY_DIR}/generated/Config.h @ONLY)

add_executable(mcc51
  src/AsmText.cpp
  src/Driver.cpp
  src/Frontend.cpp
  src/HotCalls.cpp
  src/InlineCost.cpp
  src/Intrinsics.cpp
  src/KnownPointers.cpp
  src/Link.cpp
  src/Paths.cpp
  src/PointerRange.cpp
  src/Profile.cpp
  src/Program.cpp
  src/Sources.cpp
  src/SplitConditions.cpp
  src/CodeGen/Backend.cpp
  src/CodeGen/Context.cpp
  src/CodeGen/Emit.cpp
  src/CodeGen/Frequency.cpp
  src/CodeGen/ISel.cpp
  src/CodeGen/Outline.cpp
  src/CodeGen/Peephole.cpp
  src/CodeGen/Prepare.cpp
  src/CodeGen/RegAlloc.cpp
  src/CodeGen/Widths.cpp
)
target_include_directories(mcc51 PRIVATE src ${CMAKE_BINARY_DIR}/generated
  ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
target_compile_definitions(mcc51 PRIVATE ${LLVM_DEFINITIONS_LIST})
if(MCC51_STATIC)
  # Static Clang libraries may name the shared libLLVM as a dependency
  # (Debian's do): point them at LLVM's static component libraries.
  llvm_map_components_to_libnames(MCC51_LLVM_LIBS
    abi analysis bitreader bitwriter core coroutines coverage extensions frontenddriver
    frontendhlsl frontendoffloading frontendopenmp instcombine instrumentation ipo
    irreader linker lto option passes profiledata scalaropts support target targetparser
    transformutils windowsdriver)
  foreach(t ${CLANG_EXPORTED_TARGETS})
    if(TARGET ${t})
      get_target_property(type ${t} TYPE)
      get_target_property(deps ${t} INTERFACE_LINK_LIBRARIES)
      if(type STREQUAL "STATIC_LIBRARY" AND deps AND "LLVM" IN_LIST deps)
        list(REMOVE_ITEM deps LLVM)
        list(APPEND deps ${MCC51_LLVM_LIBS})
        set_target_properties(${t} PROPERTIES INTERFACE_LINK_LIBRARIES "${deps}")
      endif()
    endif()
  endforeach()
  # LLVM's support library uses zlib and zstd; take their static archives.
  find_library(MCC51_ZLIB_STATIC libz.a REQUIRED)
  find_library(MCC51_ZSTD_STATIC libzstd.a REQUIRED)
  get_target_property(deps LLVMSupport INTERFACE_LINK_LIBRARIES)
  list(TRANSFORM deps REPLACE "^ZLIB::ZLIB$" "${MCC51_ZLIB_STATIC}")
  list(TRANSFORM deps REPLACE "^zstd::libzstd_(shared|static)$" "${MCC51_ZSTD_STATIC}")
  set_target_properties(LLVMSupport PROPERTIES INTERFACE_LINK_LIBRARIES "${deps}")
  target_link_libraries(mcc51 PRIVATE clangCodeGen clangFrontend ${MCC51_LLVM_LIBS})
  target_link_options(mcc51 PRIVATE -static-libstdc++ -static-libgcc -Wl,--gc-sections)
else()
  target_link_libraries(mcc51 PRIVATE clang-cpp LLVM)
endif()

# The build tree mirrors the installed layout: lib/mcc51 beside the
# executable here, beside bin/ when installed. See src/Paths.cpp.
set(MCC51_SUPPORT ${CMAKE_BINARY_DIR}/lib/mcc51)
file(MAKE_DIRECTORY ${MCC51_SUPPORT} ${MCC51_SUPPORT}/runtime ${MCC51_SUPPORT}/clang)
file(CREATE_LINK ${CMAKE_SOURCE_DIR}/runtime/include ${MCC51_SUPPORT}/include SYMBOLIC)
set(MCC51_BUILTIN_COPIES)
foreach(h ${MCC51_CLANG_BUILTIN_HEADERS})
  set(out ${MCC51_SUPPORT}/clang/include/${h})
  add_custom_command(OUTPUT ${out}
    COMMAND ${CMAKE_COMMAND} -E copy ${MCC51_CLANG_BUILTIN_DIR}/${h} ${out}
    DEPENDS ${MCC51_CLANG_BUILTIN_DIR}/${h})
  list(APPEND MCC51_BUILTIN_COPIES ${out})
endforeach()
add_custom_target(builtin-headers ALL DEPENDS ${MCC51_BUILTIN_COPIES})

# Runtime library: C sources compiled by mcc51 itself. mcc51 link pulls in
# the modules a program needs, each exactly once.
file(GLOB MCC51_RUNTIME_C CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/lib/*.c)
file(GLOB_RECURSE MCC51_RUNTIME_H CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/include/*.h)
set(MCC51_RUNTIME_BC)
foreach(src ${MCC51_RUNTIME_C})
  get_filename_component(name ${src} NAME_WE)
  set(bc ${MCC51_SUPPORT}/runtime/${name}.bc)
  add_custom_command(OUTPUT ${bc}
    COMMAND mcc51 -c ${src} -o ${bc}
    DEPENDS mcc51 builtin-headers ${src} ${MCC51_RUNTIME_H}
    COMMENT "mcc51 runtime ${name}.c")
  list(APPEND MCC51_RUNTIME_BC ${bc})
endforeach()
add_custom_target(runtime ALL DEPENDS ${MCC51_RUNTIME_BC})

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

install(TARGETS mcc51 RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES ${MCC51_RUNTIME_BC} DESTINATION ${CMAKE_INSTALL_LIBDIR}/mcc51/runtime)
install(DIRECTORY runtime/include/ DESTINATION ${CMAKE_INSTALL_LIBDIR}/mcc51/include)
install(FILES ${MCC51_BUILTIN_COPIES} DESTINATION ${CMAKE_INSTALL_LIBDIR}/mcc51/clang/include)
if(MCC51_BUNDLE_TOOLS)
  install(PROGRAMS ${MCC51_BUNDLE_TOOLS}/sdas8051 ${MCC51_BUNDLE_TOOLS}/sdld
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/mcc51/bin)
endif()
install(FILES LICENSE README.md docs/ABI.md docs/OPTIMIZATIONS.md docs/PROFILE.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(DIRECTORY examples/ DESTINATION ${CMAKE_INSTALL_DATADIR}/mcc51/examples)

# Source distribution from the committed tree; see .gitattributes.
add_custom_target(dist
  COMMAND git -C ${CMAKE_SOURCE_DIR} archive --format=tar.gz
    --prefix=mcc51-${PROJECT_VERSION}/ -o ${CMAKE_BINARY_DIR}/mcc51-${PROJECT_VERSION}.tar.gz HEAD
  COMMENT "Writing mcc51-${PROJECT_VERSION}.tar.gz"
  VERBATIM)

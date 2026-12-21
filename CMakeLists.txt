cmake_minimum_required(VERSION 3.24)
project(mcc51 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(MCC51_LLVM_VERSION 23.1.7)
find_package(LLVM ${MCC51_LLVM_VERSION} REQUIRED CONFIG)
if(NOT LLVM_PACKAGE_VERSION VERSION_EQUAL MCC51_LLVM_VERSION)
  message(FATAL_ERROR "mcc51 needs LLVM ${MCC51_LLVM_VERSION}, found ${LLVM_PACKAGE_VERSION}")
endif()
find_program(MCC51_CLANG NAMES clang-${LLVM_VERSION_MAJOR} clang REQUIRED)
execute_process(COMMAND ${MCC51_CLANG} --version OUTPUT_VARIABLE MCC51_CLANG_VERSION_TEXT)
string(REGEX MATCH "clang version ([0-9.]+)" _ ${MCC51_CLANG_VERSION_TEXT})
if(NOT CMAKE_MATCH_1 VERSION_EQUAL MCC51_LLVM_VERSION)
  message(FATAL_ERROR "mcc51 needs Clang ${MCC51_LLVM_VERSION}, ${MCC51_CLANG} is ${CMAKE_MATCH_1}")
endif()
execute_process(COMMAND ${MCC51_CLANG} -print-resource-dir
                OUTPUT_VARIABLE MCC51_CLANG_RESOURCE_DIR OUTPUT_STRIP_TRAILING_WHITESPACE)

# SDCC's assembler and linker; s51 runs the execution tests.
set(MCC51_SDCC_HINTS ${CMAKE_SOURCE_DIR}/../sdcc-local/bin ${CMAKE_SOURCE_DIR}/../lab/private/tools/sdcc/bin)
find_program(MCC51_SDAS sdas8051 HINTS ${MCC51_SDCC_HINTS} REQUIRED)
find_program(MCC51_SDLD sdld HINTS ${MCC51_SDCC_HINTS} REQUIRED)
find_program(MCC51_S51 s51 HINTS ${MCC51_SDCC_HINTS})
find_program(MCC51_SDCC sdcc HINTS ${MCC51_SDCC_HINTS})

separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-rtti)

configure_file(src/Config.h.in ${CMAKE_BINARY_DIR}/generated/Config.h @ONLY)

add_executable(mcc51
  src/AsmText.cpp
  src/Driver.cpp
  src/Frontend.cpp
  src/Intrinsics.cpp
  src/Link.cpp
  src/PointerRange.cpp
  src/Program.cpp
  src/CodeGen/Backend.cpp
  src/CodeGen/Context.cpp
  src/CodeGen/Emit.cpp
  src/CodeGen/ISel.cpp
  src/CodeGen/Peephole.cpp
  src/CodeGen/Prepare.cpp
  src/CodeGen/RegAlloc.cpp
  src/CodeGen/Widths.cpp
)
target_include_directories(mcc51 PRIVATE src ${CMAKE_BINARY_DIR}/generated ${LLVM_INCLUDE_DIRS})
target_compile_definitions(mcc51 PRIVATE ${LLVM_DEFINITIONS_LIST})
target_link_libraries(mcc51 PRIVATE LLVM)

enable_testing()
add_subdirectory(tests)

# Runtime library: C sources compiled by mcc51 itself. mcc51 link pulls in
# the modules a program needs, each exactly once.
file(GLOB MCC51_RUNTIME_C CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/lib/*.c)
file(GLOB MCC51_RUNTIME_H CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/include/*.h
     ${CMAKE_SOURCE_DIR}/runtime/include/mcc51/*.h)
set(MCC51_RUNTIME_BC)
foreach(src ${MCC51_RUNTIME_C})
  get_filename_component(name ${src} NAME_WE)
  set(bc ${CMAKE_BINARY_DIR}/runtime/${name}.bc)
  add_custom_command(OUTPUT ${bc}
    COMMAND mcc51 -c ${src} -o ${bc}
    DEPENDS mcc51 ${src} ${MCC51_RUNTIME_H}
    COMMENT "mcc51 runtime ${name}.c")
  list(APPEND MCC51_RUNTIME_BC ${bc})
endforeach()
add_custom_target(runtime ALL DEPENDS ${MCC51_RUNTIME_BC})

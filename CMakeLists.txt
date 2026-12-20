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

separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-rtti)

configure_file(src/Config.h.in ${CMAKE_BINARY_DIR}/generated/Config.h @ONLY)

add_executable(mcc51
  src/Driver.cpp
  src/Frontend.cpp
  src/Link.cpp
)
target_include_directories(mcc51 PRIVATE src ${CMAKE_BINARY_DIR}/generated ${LLVM_INCLUDE_DIRS})
target_compile_definitions(mcc51 PRIVATE ${LLVM_DEFINITIONS_LIST})
target_link_libraries(mcc51 PRIVATE LLVM)

enable_testing()
add_subdirectory(tests)

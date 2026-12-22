find_program(LIT NAMES lit llvm-lit HINTS ${LLVM_TOOLS_BINARY_DIR})
find_program(FILECHECK NAMES FileCheck HINTS ${LLVM_TOOLS_BINARY_DIR})
if(NOT LIT OR NOT FILECHECK OR NOT MCC51_SDAS OR NOT MCC51_SDLD OR NOT MCC51_S51 OR NOT MCC51_SDCC)
  message(STATUS "Tests need lit, FileCheck and SDCC with s51; not configuring them")
  return()
endif()
configure_file(lit.site.cfg.py.in ${CMAKE_CURRENT_BINARY_DIR}/lit.site.cfg.py @ONLY)
add_test(NAME lit COMMAND ${LIT} -sv ${CMAKE_CURRENT_BINARY_DIR})
add_custom_target(check COMMAND ${LIT} -sv ${CMAKE_CURRENT_BINARY_DIR} DEPENDS mcc51 runtime USES_TERMINAL)

# Not part of check: about 16 minutes with 11 jobs. The default is half the cores.
set(MCC51_GENERATED_SEEDS 1-4000 CACHE STRING "Seeds of the programs check-generated runs")
add_custom_target(check-generated
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/generated/check.py
        --mcc51 $<TARGET_FILE:mcc51> --s51 ${MCC51_S51} ${MCC51_GENERATED_SEEDS}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/generated/widths.py
        --mcc51 $<TARGET_FILE:mcc51> --s51 ${MCC51_S51}
    COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/generated/checked.py
        --mcc51 $<TARGET_FILE:mcc51> --s51 ${MCC51_S51}
    DEPENDS mcc51 runtime USES_TERMINAL VERBATIM)

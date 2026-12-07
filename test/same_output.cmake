# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Brian Hamon
#
# ctest: two programs print the same output for the same input.
# Run with -DA=program -DB=program -DINPUT=file.
foreach(prog A B)
    execute_process(COMMAND ${${prog}} ${INPUT}
                    OUTPUT_VARIABLE out_${prog} ERROR_VARIABLE err_${prog}
                    RESULT_VARIABLE rc_${prog})
    if(NOT rc_${prog} EQUAL 0)
        message(FATAL_ERROR "${${prog}} failed (${rc_${prog}}):\n${err_${prog}}")
    endif()
endforeach()
if(out_A STREQUAL "")
    message(FATAL_ERROR "${A} printed nothing")
endif()
if(NOT out_A STREQUAL out_B OR NOT err_A STREQUAL err_B)
    message(FATAL_ERROR "the outputs differ\n--- ${A}\n${out_A}${err_A}--- ${B}\n${out_B}${err_B}")
endif()
message(STATUS "same output: ${err_A}")

# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Brian Hamon
#
# ctest: a program prints the expected output for an input.
# Run with -DPROG=program -DINPUT=file -DEXPECTED=file, and -DARGS=list for
# options to put before the input.
# Windows writes standard output in text mode, with CRLF line ends; the
# comparison ignores CRs (the expected output has none).
execute_process(COMMAND ${PROG} ${ARGS} ${INPUT}
                OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${PROG} failed (${rc}):\n${err}")
endif()
file(READ ${EXPECTED} expected)
string(REPLACE "\r" "" out "${out}")
if(NOT out STREQUAL expected)
    message(FATAL_ERROR "unexpected output\n--- expected\n${expected}--- got\n${out}")
endif()

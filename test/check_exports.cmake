# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Brian Hamon
#
# ctest: the shared libraries export the documented API and nothing else.
# Run with -DNM=path/to/nm -DLIBS=libjstrm.so;libjdom.so (ELF platforms).
#
# Allowed: jstrm_* and jdom_* functions and data. The vectors (vector.h) are
# all internal, so any *_vector_* symbol, like everything else, must be hidden.
set(bad "")
set(count 0)
foreach(lib IN LISTS LIBS)
    execute_process(COMMAND ${NM} -D --defined-only ${lib}
                    OUTPUT_VARIABLE out RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${NM} failed on ${lib}")
    endif()
    string(REPLACE "\n" ";" lines "${out}")
    foreach(line IN LISTS lines)
        # "<address> <type> <name>"; only global code and data count
        if(NOT line MATCHES "^[0-9a-fA-F]+ [TDBRV] ([^ @]+)")
            continue()
        endif()
        set(sym "${CMAKE_MATCH_1}")
        math(EXPR count "${count} + 1")
        if(NOT sym MATCHES "^(jstrm|jdom)_" OR sym MATCHES "_vector_")
            list(APPEND bad "${sym} (${lib})")
        endif()
    endforeach()
endforeach()
if(count EQUAL 0)
    message(FATAL_ERROR "no exported symbols found in ${LIBS}")
endif()
if(bad)
    list(JOIN bad "\n  " text)
    message(FATAL_ERROR "exported but not part of the API:\n  ${text}")
endif()
message(STATUS "${count} exported symbols, all public")

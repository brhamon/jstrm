# ctest: jdom_dump parses, sorts, and pretty-prints (run with -DPROG=path)
execute_process(COMMAND ${CMAKE_COMMAND} -E echo [=[{"b":[1,2.50],"a":null}]=]
                COMMAND ${PROG} -p -w sort-keys
                OUTPUT_VARIABLE out RESULT_VARIABLE rc)
set(expect "{\n  \"a\": null,\n  \"b\": [\n    1,\n    2.5\n  ]\n}\n")
if(NOT rc EQUAL 0 OR NOT out STREQUAL expect)
    message(FATAL_ERROR "jdom_dump: exit ${rc}, output:\n${out}")
endif()

# ctest: jdom_dump end to end (run with -DPROG=path -DWORK=scratch-dir; needs
# CMake 3.18). Exact bytes matter: jdom_dump reads and writes binary on every
# platform, so CRLF input parses like LF input, and the output has LF, or
# exactly CRLF with -w crlf. The bytes are compared exactly: files are written
# with an explicit NEWLINE_STYLE (file(WRITE) adds CRs on Windows), and the
# output goes to a file, compared in hex (OUTPUT_VARIABLE alters CRs).

file(MAKE_DIRECTORY ${WORK})

# input(<name> <UNIX|CRLF> <content>): a file in WORK, its "\n"s written as given
function(input name style content)
    file(CONFIGURE OUTPUT ${WORK}/${name} CONTENT "${content}" @ONLY NEWLINE_STYLE ${style})
endfunction()

# check(<name> <expected output> <input> <args>...): run jdom_dump on the input
# file, or with it on standard input when it is given as "<FILE"
function(check name expect input)
    set(out ${WORK}/out.bin)
    if(input MATCHES "^<(.+)")
        execute_process(COMMAND ${PROG} ${ARGN} INPUT_FILE ${WORK}/${CMAKE_MATCH_1}
                        OUTPUT_FILE ${out} RESULT_VARIABLE rc)
    else()
        execute_process(COMMAND ${PROG} ${ARGN} ${WORK}/${input}
                        OUTPUT_FILE ${out} RESULT_VARIABLE rc)
    endif()
    file(READ ${out} got HEX)
    string(HEX "${expect}" want)
    if(NOT rc EQUAL 0 OR NOT got STREQUAL want)
        file(READ ${out} text)
        string(REPLACE "\r" "\\r" text "${text}")
        string(REPLACE "\r" "\\r" expect "${expect}")
        message(SEND_ERROR "jdom_dump ${name}: exit ${rc}\n"
                           "expected:\n${expect}\ngot:\n${text}")
    endif()
endfunction()

input(doc.json UNIX [=[{"b":[1,2.50],"a":null}]=])
input(crlf.json CRLF "{\n  \"b\": [1,\n    2.50],\n  \"a\": null\n}\n")
input(crlf.jsonl CRLF "{\"a\":1}\n\n[2]\n")

# parses, sorts, and pretty-prints
check("pretty" "{\n  \"a\": null,\n  \"b\": [\n    1,\n    2.5\n  ]\n}\n"
      <doc.json -p -w sort-keys)
# CRLF input, from a file and from standard input
check("CRLF file" "{\"b\":[1,2.5],\"a\":null}\n" crlf.json)
check("CRLF stdin" "{\"b\":[1,2.5],\"a\":null}\n" <crlf.json)
check("CRLF JSON Lines" "{\"a\":1}\n[2]\n" <crlf.jsonl -x jsonl)
# CRLF output comes out exactly (no extra CR on Windows)
check("CRLF output" "{\r\n  \"b\": [\r\n    1,\r\n    2.5\r\n  ],\r\n  \"a\": null\r\n}\r\n"
      doc.json -p -w crlf)

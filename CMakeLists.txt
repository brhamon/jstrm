# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Brian Hamon
#
# CMake build for jstrm and jdom (the Makefile remains, for development).
#
#   cmake -S . -B out/build/default [-DBUILD_SHARED_LIBS=ON] [-DCMAKE_BUILD_TYPE=Release]
#   cmake --build out/build/default
#   ctest --test-dir out/build/default
#   cmake --install out/build/default [--prefix /usr/local]
#
# Installs libjstrm and libjdom, their headers (in include/jstrm), CMake
# package files (find_package(jstrm): targets jstrm::jstrm and jstrm::jdom),
# pkg-config files (jstrm.pc, jdom.pc), and the jdom_dump program.
cmake_minimum_required(VERSION 3.14)

# MSVC: don't put /W3 in the default flags (jstrm_warnings adds /W4)
if(POLICY CMP0092)
    cmake_policy(SET CMP0092 NEW)
endif()

# the version has one home: the JSTRM_VERSION_* macros in jstrm.h
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/jstrm.h" _jstrm_version_lines
     REGEX "^#define JSTRM_VERSION_(MAJOR|MINOR|PATCH) [0-9]+$")
foreach(_part MAJOR MINOR PATCH)
    string(REGEX REPLACE ".*#define JSTRM_VERSION_${_part} ([0-9]+).*" "\\1"
           _jstrm_${_part} "${_jstrm_version_lines}")
endforeach()

project(jstrm
        VERSION ${_jstrm_MAJOR}.${_jstrm_MINOR}.${_jstrm_PATCH}
        DESCRIPTION "Streaming JSON parser (jstrm) and DOM (jdom) in C"
        LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_jstrm_top_level ON)
else()
    set(_jstrm_top_level OFF) # added with add_subdirectory or FetchContent
endif()

option(BUILD_SHARED_LIBS "Build shared libraries" OFF)
option(JSTRM_BUILD_TESTS "Build the tests (run them with ctest)" ${_jstrm_top_level})
option(JSTRM_BUILD_TOOLS "Build jdom_dump and the demo programs" ${_jstrm_top_level})
option(JSTRM_INSTALL "Generate install rules" ${_jstrm_top_level})
option(JSTRM_SANITIZE "Build the unit tests with AddressSanitizer and UBSan (MSVC: ASan only)" OFF)
option(JSTRM_WERROR "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Programs and DLLs in one directory, so Windows finds the DLLs when the
# programs and tests run from the build tree
if(_jstrm_top_level AND NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin)
endif()

# Before 1.0, any minor release could change the ABI, so the soname carried
# the minor version (libjstrm.so.0.3); from 1.0 on, only the major version.
if(PROJECT_VERSION_MAJOR EQUAL 0)
    set(JSTRM_SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})
    set(JSTRM_COMPAT SameMinorVersion)
else()
    set(JSTRM_SOVERSION ${PROJECT_VERSION_MAJOR})
    set(JSTRM_COMPAT SameMajorVersion)
endif()

# libm: jstrm uses ldexp, jdom floor and log10 (not a separate library everywhere)
include(CheckLibraryExists)
check_library_exists(m ldexp "" JSTRM_HAVE_LIBM)
set(JSTRM_LIBM "")
if(JSTRM_HAVE_LIBM)
    set(JSTRM_LIBM m)
endif()

function(jstrm_warnings target)
    # MSVC first: clang-cl is "Clang" too, but takes cl's options, and its
    # -Wall means -Weverything; its /W4 means -Wall -Wextra
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(JSTRM_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        if(JSTRM_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

set(JSTRM_PUBLIC_HEADERS jstrm.h jstrm_export.h)
set(JDOM_PUBLIC_HEADERS jdom.h)

# ------------------------------------------------------------------ libraries

add_library(jstrm jstrm.c jstrm_vectors.c)
add_library(jdom jdom.c jdom_vectors.c)
add_library(jstrm::jstrm ALIAS jstrm)
add_library(jstrm::jdom ALIAS jdom)

foreach(lib jstrm jdom)
    target_compile_features(${lib} PUBLIC c_std_11)
    string(TOUPPER ${lib} _LIB)
    set_target_properties(${lib} PROPERTIES
        C_EXTENSIONS OFF
        # export only what JSTRM_API/JDOM_API mark (jstrm_export.h), as on Windows
        C_VISIBILITY_PRESET hidden
        VERSION ${PROJECT_VERSION}
        SOVERSION ${JSTRM_SOVERSION}
        # building the DLL: JSTRM_API/JDOM_API export (jstrm_export.h)
        DEFINE_SYMBOL ${_LIB}_EXPORTS)
    if(NOT BUILD_SHARED_LIBS)
        # static: no dllimport, here and in everything that links the library
        target_compile_definitions(${lib} PUBLIC JSTRM_STATIC)
    endif()
    target_include_directories(${lib} PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/jstrm>)
    target_link_libraries(${lib} PRIVATE ${JSTRM_LIBM})
    jstrm_warnings(${lib})
endforeach()
set_target_properties(jstrm PROPERTIES PUBLIC_HEADER "${JSTRM_PUBLIC_HEADERS}")
set_target_properties(jdom PROPERTIES PUBLIC_HEADER "${JDOM_PUBLIC_HEADERS}")
target_link_libraries(jdom PUBLIC jstrm)

# --------------------------------------------------------------- programs

if(JSTRM_BUILD_TOOLS)
    add_executable(jdom_dump tools/jdom_dump.c)
    target_link_libraries(jdom_dump PRIVATE jdom)
    # a jstrm client that echoes its input (JSONTestSuite runs it; see test/jsonts.sh)
    add_executable(jstrm_cli test/jstrm_cli.c test/jstrm_cli_minimal.c test/jstrm_cli_flatten.c)
    target_link_libraries(jstrm_cli PRIVATE jstrm)
    # examples/: programs that show how to use the libraries
    add_executable(saxout examples/saxout.c)
    target_link_libraries(saxout PRIVATE jstrm)
    foreach(prog ghruns echo)
        add_executable(${prog}_jstrm examples/${prog}_jstrm.c)
        target_link_libraries(${prog}_jstrm PRIVATE jstrm)
        add_executable(${prog}_jdom examples/${prog}_jdom.c)
        target_link_libraries(${prog}_jdom PRIVATE jdom)
    endforeach()
    add_executable(sse_jdom examples/sse_jdom.c)
    target_link_libraries(sse_jdom PRIVATE jdom)
    foreach(prog jdom_dump jstrm_cli saxout ghruns_jstrm ghruns_jdom echo_jstrm echo_jdom sse_jdom)
        target_compile_definitions(${prog} PRIVATE _GNU_SOURCE) # open, read (tools/prog_util.h)
        jstrm_warnings(${prog})
        if(MSVC)
            # strerror, _open: the suggested *_s replacements aren't portable C
            target_compile_definitions(${prog} PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
    endforeach()
    if(MSVC)
        # unreferenced parameters: jstrm_cli marks its JSTRM_UNUSED, which MSVC
        # can't express; gcc and clang still check them. The other programs use
        # (void) instead, so MSVC checks them too.
        target_compile_options(jstrm_cli PRIVATE /wd4100)
    endif()
endif()

# ------------------------------------------------------------------ tests

if(JSTRM_BUILD_TESTS)
    enable_testing()
    # JSTRM_SANITIZE: ASan and UBSan with gcc and clang; MSVC's cl has ASan only
    set(_jstrm_msvc_asan OFF)
    if(JSTRM_SANITIZE AND MSVC)
        if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
            set(_jstrm_msvc_asan ON)
            # the run-time checks in Debug builds (/RTC1) can't be combined with ASan
            string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
            # ASan's runtime DLL is beside cl.exe; the tests find it there
            get_filename_component(_jstrm_asan_dir "${CMAKE_C_COMPILER}" DIRECTORY)
        else()
            message(WARNING "JSTRM_SANITIZE: not supported with clang-cl; "
                            "use MSVC's cl (AddressSanitizer) or gcc/clang on Linux")
        endif()
    endif()
    # The tests compile the library sources themselves, with the allocation
    # hooks pointing at the tests' failure-injecting allocator.
    set(_test_alloc JSTRM_MALLOC=test_malloc JSTRM_REALLOC=test_realloc JSTRM_FREE=test_free)
    add_executable(jstrm_test test/jstrm_test.c jstrm.c jstrm_vectors.c)
    add_executable(jdom_test test/jdom_test.c jdom.c jdom_vectors.c jstrm.c jstrm_vectors.c)
    # the vector.h container macros, through int_vector (the default allocator)
    add_executable(int_vector_test test/int_vector_test.c jstrm_vectors.c)
    foreach(t jstrm_test jdom_test int_vector_test)
        target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_definitions(${t} PRIVATE _GNU_SOURCE JSTRM_STATIC)
        if(NOT t STREQUAL "int_vector_test")
            target_compile_definitions(${t} PRIVATE ${_test_alloc})
        endif()
        if(MSVC)
            # getenv, strcat, fopen: the suggested *_s replacements aren't portable C
            target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
        endif()
        target_compile_features(${t} PRIVATE c_std_11)
        target_link_libraries(${t} PRIVATE ${JSTRM_LIBM})
        jstrm_warnings(${t})
        if(JSTRM_SANITIZE AND NOT MSVC AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${t} PRIVATE -fsanitize=address,undefined
                                   -fno-omit-frame-pointer -fno-sanitize-recover=all)
            target_link_options(${t} PRIVATE -fsanitize=address,undefined)
        elseif(_jstrm_msvc_asan)
            target_compile_options(${t} PRIVATE /fsanitize=address)
        endif()
        add_test(NAME ${t} COMMAND ${t})
        if(_jstrm_msvc_asan AND NOT CMAKE_VERSION VERSION_LESS 3.22)
            set_tests_properties(${t} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_jstrm_asan_dir}")
        endif()
    endforeach()
    # the public API through the built libraries (catches missing DLL exports)
    add_executable(api_test test/api_test.c)
    target_link_libraries(api_test PRIVATE jdom)
    jstrm_warnings(api_test)
    # the installed headers must compile cleanly in programs with strict
    # warnings; api_test and cxx_test include only those headers
    set(_jstrm_strict_c -Wconversion -Wsign-conversion -Wshadow -Wcast-qual -Wpedantic)
    set(_jstrm_strict_cxx ${_jstrm_strict_c} -Wold-style-cast -Wzero-as-null-pointer-constant)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        target_compile_options(api_test PRIVATE ${_jstrm_strict_c})
    endif()
    add_test(NAME api_test COMMAND api_test)
    # the headers work from C++ and link against the C libraries (extern "C")
    include(CheckLanguage)
    check_language(CXX)
    if(CMAKE_CXX_COMPILER)
        enable_language(CXX)
        add_executable(cxx_test test/cxx_test.cpp)
        set_target_properties(cxx_test PROPERTIES CXX_STANDARD 11 CXX_EXTENSIONS OFF)
        target_link_libraries(cxx_test PRIVATE jdom)
        jstrm_warnings(cxx_test)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
            target_compile_options(cxx_test PRIVATE ${_jstrm_strict_cxx})
        endif()
        add_test(NAME cxx_test COMMAND cxx_test)
    endif()
    if(BUILD_SHARED_LIBS AND UNIX AND NOT APPLE AND CMAKE_NM)
        # the shared libraries export the documented API and nothing else
        add_test(NAME exports
                 COMMAND ${CMAKE_COMMAND} -DNM=${CMAKE_NM}
                         -DLIBS=$<TARGET_FILE:jstrm>$<SEMICOLON>$<TARGET_FILE:jdom>
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/test/check_exports.cmake)
    endif()
    if(TARGET ghruns_jstrm)
        # the examples still work: each ghruns filters the sample, and rejects input
        # that isn't JSON
        foreach(prog ghruns_jstrm ghruns_jdom)
            add_test(NAME example_${prog}
                     COMMAND ${prog} head_branch=main event=push ${CMAKE_CURRENT_SOURCE_DIR}/examples/ghruns.json)
            set_tests_properties(example_${prog} PROPERTIES PASS_REGULAR_EXPRESSION "2 of 8 runs shown")
            add_test(NAME example_${prog}_bad_input
                     COMMAND ${prog} ${CMAKE_CURRENT_SOURCE_DIR}/examples/${prog}.c)
            set_tests_properties(example_${prog}_bad_input PROPERTIES WILL_FAIL TRUE)
        endforeach()
        # the jstrm and jdom versions print the same thing
        add_test(NAME example_ghruns_same_output
                 COMMAND ${CMAKE_COMMAND} -DA=$<TARGET_FILE:ghruns_jstrm> -DB=$<TARGET_FILE:ghruns_jdom>
                         -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/examples/ghruns.json
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/test/same_output.cmake)
        # each echo writes the sample compactly, writes its output again unchanged,
        # and rejects input that isn't JSON
        foreach(prog echo_jstrm echo_jdom)
            add_test(NAME example_${prog}
                     COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:${prog}>
                             -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/examples/echo.json
                             -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/examples/echo.expected
                             -P ${CMAKE_CURRENT_SOURCE_DIR}/test/expect_output.cmake)
            add_test(NAME example_${prog}_again
                     COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:${prog}>
                             -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/examples/echo.expected
                             -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/examples/echo.expected
                             -P ${CMAKE_CURRENT_SOURCE_DIR}/test/expect_output.cmake)
            add_test(NAME example_${prog}_bad_input
                     COMMAND ${prog} ${CMAKE_CURRENT_SOURCE_DIR}/examples/${prog}.c)
            set_tests_properties(example_${prog}_bad_input PROPERTIES WILL_FAIL TRUE)
        endforeach()
        # sse_jdom prints the text of the sample streams, and rejects an event
        # that isn't JSON
        add_test(NAME example_sse_jdom_chat
                 COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:sse_jdom>
                         -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/examples/sse_chat.txt
                         -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/examples/sse_chat.expected
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/test/expect_output.cmake)
        add_test(NAME example_sse_jdom_responses
                 COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:sse_jdom>
                         -DARGS=-e$<SEMICOLON>response.output_text.delta$<SEMICOLON>-p$<SEMICOLON>.delta
                         -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/examples/sse_responses.txt
                         -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/examples/sse_responses.expected
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/test/expect_output.cmake)
        add_test(NAME example_sse_jdom_bad_event
                 COMMAND sse_jdom ${CMAKE_CURRENT_SOURCE_DIR}/test/sse_bad_event.txt)
        set_tests_properties(example_sse_jdom_bad_event PROPERTIES WILL_FAIL TRUE)
    endif()
    if(TARGET jdom_dump AND NOT CMAKE_VERSION VERSION_LESS 3.18)
        # the installed tool works end to end, byte for byte (needs CMake 3.18)
        add_test(NAME jdom_dump
                 COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:jdom_dump>
                         -DWORK=${CMAKE_CURRENT_BINARY_DIR}/jdom_dump_test
                         -P ${CMAKE_CURRENT_SOURCE_DIR}/test/jdom_dump_test.cmake)
    endif()
endif()

# ---------------------------------------------------------------- install

if(JSTRM_INSTALL)
    install(TARGETS jstrm jdom
            EXPORT jstrmTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/jstrm)
    if(TARGET jdom_dump)
        install(TARGETS jdom_dump RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()

    set(_cmake_dir ${CMAKE_INSTALL_LIBDIR}/cmake/jstrm)
    install(EXPORT jstrmTargets NAMESPACE jstrm:: DESTINATION ${_cmake_dir})
    configure_package_config_file(cmake/jstrmConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/jstrmConfig.cmake
        INSTALL_DESTINATION ${_cmake_dir})
    write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/jstrmConfigVersion.cmake
        COMPATIBILITY ${JSTRM_COMPAT})
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/jstrmConfig.cmake
                  ${CMAKE_CURRENT_BINARY_DIR}/jstrmConfigVersion.cmake
            DESTINATION ${_cmake_dir})

    # pkg-config: paths relative to ${prefix} when the install dirs are relative
    foreach(dir LIBDIR INCLUDEDIR)
        if(IS_ABSOLUTE "${CMAKE_INSTALL_${dir}}")
            set(PC_${dir} "${CMAKE_INSTALL_${dir}}")
        else()
            set(PC_${dir} "\${prefix}/${CMAKE_INSTALL_${dir}}")
        endif()
    endforeach()
    # The prefix is found from the .pc file's own location (${pcfiledir}), so the
    # files stay right whatever prefix is given at install time
    # (cmake --install --prefix) or if the installed tree is moved. With an
    # absolute LIBDIR that can't work, and the configured prefix is used.
    if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
        set(PC_PREFIX "${CMAKE_INSTALL_PREFIX}")
    else()
        # one ".." for each directory in LIBDIR/pkgconfig
        string(REGEX REPLACE "[^/]+" ".." _pc_up "${CMAKE_INSTALL_LIBDIR}/pkgconfig")
        set(PC_PREFIX "\${pcfiledir}/${_pc_up}")
    endif()
    set(PC_VERSION "${PROJECT_VERSION}")
    set(PC_LIBM "")
    if(JSTRM_HAVE_LIBM)
        set(PC_LIBM "-lm")
    endif()
    set(PC_CFLAGS "")
    if(NOT BUILD_SHARED_LIBS)
        set(PC_CFLAGS " -DJSTRM_STATIC") # see jstrm_export.h
    endif()
    foreach(pc jstrm jdom)
        configure_file(${pc}.pc.in ${CMAKE_CURRENT_BINARY_DIR}/${pc}.pc @ONLY)
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${pc}.pc
                DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
    endforeach()
endif()

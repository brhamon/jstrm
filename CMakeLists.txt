# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Brian Hamon
#
# CMake build for jstrm and jdom (the Makefile remains, for development).
#
#   cmake -S . -B build [-DBUILD_SHARED_LIBS=ON] [-DCMAKE_BUILD_TYPE=Release]
#   cmake --build build
#   ctest --test-dir build
#   cmake --install build [--prefix /usr/local]
#
# Installs libjstrm and libjdom, their headers (in include/jstrm), CMake
# package files (find_package(jstrm): targets jstrm::jstrm and jstrm::jdom),
# pkg-config files (jstrm.pc, jdom.pc), and the jdom_dump program.
cmake_minimum_required(VERSION 3.14)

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
option(JSTRM_SANITIZE "Build the tests with AddressSanitizer and UBSan" OFF)
option(JSTRM_WERROR "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Before 1.0, any minor release may change the ABI, so the soname carries the
# minor version (libjstrm.so.0.2); from 1.0 on, only the major version.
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
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        if(JSTRM_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    elseif(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(JSTRM_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    endif()
endfunction()

set(JSTRM_PUBLIC_HEADERS jstrm.h jstrm_vectors.h vector.h)
set(JDOM_PUBLIC_HEADERS jdom.h jdom_vectors.h)

# ------------------------------------------------------------------ libraries

add_library(jstrm jstrm.c jstrm_vectors.c)
add_library(jdom jdom.c jdom_vectors.c)
add_library(jstrm::jstrm ALIAS jstrm)
add_library(jstrm::jdom ALIAS jdom)

foreach(lib jstrm jdom)
    target_compile_features(${lib} PUBLIC c_std_11)
    set_target_properties(${lib} PROPERTIES
        C_EXTENSIONS OFF
        VERSION ${PROJECT_VERSION}
        SOVERSION ${JSTRM_SOVERSION}
        # no export annotations yet: export everything from a Windows DLL
        WINDOWS_EXPORT_ALL_SYMBOLS ON)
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
    if(UNIX)
        add_executable(jdom_dump jdom_dump.c)
        target_link_libraries(jdom_dump PRIVATE jdom)
        add_executable(jstrm_main main.c minimal.c flatten.c)
        set_target_properties(jstrm_main PROPERTIES OUTPUT_NAME main)
        target_link_libraries(jstrm_main PRIVATE jstrm)
        add_executable(jstrm_example example.c)
        set_target_properties(jstrm_example PROPERTIES OUTPUT_NAME example)
        target_link_libraries(jstrm_example PRIVATE jstrm)
        foreach(prog jdom_dump jstrm_main jstrm_example)
            target_compile_definitions(${prog} PRIVATE _GNU_SOURCE) # getopt, open
            jstrm_warnings(${prog})
        endforeach()
    else()
        message(STATUS "jstrm: the programs need POSIX (getopt, unistd.h); not building them")
    endif()
endif()

# ------------------------------------------------------------------ tests

if(JSTRM_BUILD_TESTS)
    enable_testing()
    # The tests compile the library sources themselves, with the allocation
    # hooks pointing at the tests' failure-injecting allocator.
    set(_test_alloc JSTRM_MALLOC=test_malloc JSTRM_REALLOC=test_realloc JSTRM_FREE=test_free)
    add_executable(jstrm_test test/jstrm_test.c jstrm.c jstrm_vectors.c)
    add_executable(jdom_test test/jdom_test.c jdom.c jdom_vectors.c jstrm.c jstrm_vectors.c)
    foreach(t jstrm_test jdom_test)
        target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_definitions(${t} PRIVATE _GNU_SOURCE ${_test_alloc})
        target_compile_features(${t} PRIVATE c_std_11)
        target_link_libraries(${t} PRIVATE ${JSTRM_LIBM})
        jstrm_warnings(${t})
        if(JSTRM_SANITIZE AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${t} PRIVATE -fsanitize=address,undefined
                                   -fno-omit-frame-pointer -fno-sanitize-recover=all)
            target_link_options(${t} PRIVATE -fsanitize=address,undefined)
        endif()
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
    if(TARGET jdom_dump)
        # the installed tool works end to end
        add_test(NAME jdom_dump_pretty
                 COMMAND ${CMAKE_COMMAND} -DPROG=$<TARGET_FILE:jdom_dump>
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
    set(PC_PREFIX "${CMAKE_INSTALL_PREFIX}")
    set(PC_VERSION "${PROJECT_VERSION}")
    set(PC_LIBM "")
    if(JSTRM_HAVE_LIBM)
        set(PC_LIBM "-lm")
    endif()
    foreach(pc jstrm jdom)
        configure_file(${pc}.pc.in ${CMAKE_CURRENT_BINARY_DIR}/${pc}.pc @ONLY)
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${pc}.pc
                DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
    endforeach()
endif()

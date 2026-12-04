cmake_minimum_required(VERSION 3.20)

if (NOT DEFINED BUILD_UPDATER_EXE OR NOT EXISTS "${BUILD_UPDATER_EXE}")
    message(FATAL_ERROR "BUILD_UPDATER_EXE not set or missing: ${BUILD_UPDATER_EXE}")
endif()

set(scratch_dir "${CMAKE_CURRENT_BINARY_DIR}/build_updater_test_tmp")
file(REMOVE_RECURSE "${scratch_dir}")
file(MAKE_DIRECTORY "${scratch_dir}")

# 1. Valid build.h must increment PROGRAM_BUILD and PROGRAM_BUILD_S cleanly
file(WRITE "${scratch_dir}/build.h"
"// Build 41\n#ifndef _RES_BUILD_\n#define _RES_BUILD_\n\n#define PROGRAM_BUILD 41\n#define PROGRAM_BUILD_S \"41\"\n\n#endif\n")

execute_process(
    COMMAND "${BUILD_UPDATER_EXE}" --dir "${scratch_dir}"
    RESULT_VARIABLE rc_ok
)
if (NOT rc_ok EQUAL 0)
    message(FATAL_ERROR "Expected build_updater to succeed on valid build.h, got exit ${rc_ok}")
endif()

file(READ "${scratch_dir}/build.h" updated_content)
if (NOT updated_content MATCHES "#define PROGRAM_BUILD 42" OR NOT updated_content MATCHES "#define PROGRAM_BUILD_S \"42\"")
    message(FATAL_ERROR "Unexpected updated build.h contents:\n${updated_content}")
endif()

# 2. Corrupt build.h must fail non-zero and leave the existing file unchanged
set(corrupt_text "// corrupted build file\n#define OTHER_MACRO 1\n")
file(WRITE "${scratch_dir}/build.h" "${corrupt_text}")

execute_process(
    COMMAND "${BUILD_UPDATER_EXE}" --dir "${scratch_dir}"
    RESULT_VARIABLE rc_bad
    OUTPUT_QUIET
    ERROR_QUIET
)
if (rc_bad EQUAL 0)
    message(FATAL_ERROR "Expected build_updater to fail on corrupt build.h, but it exited 0")
endif()

file(READ "${scratch_dir}/build.h" after_bad_content)
if (NOT "${after_bad_content}" STREQUAL "${corrupt_text}")
    message(FATAL_ERROR "Corrupt build.h should remain unmodified on error")
endif()

file(REMOVE_RECURSE "${scratch_dir}")
message(STATUS "build_updater_tests passed.")

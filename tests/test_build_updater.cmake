cmake_minimum_required(VERSION 3.20)

if (NOT DEFINED POWERSHELL_EXECUTABLE OR NOT EXISTS "${POWERSHELL_EXECUTABLE}")
    message(FATAL_ERROR "POWERSHELL_EXECUTABLE not set or missing: ${POWERSHELL_EXECUTABLE}")
endif()
if (NOT DEFINED UPDATE_BUILD_SCRIPT OR NOT EXISTS "${UPDATE_BUILD_SCRIPT}")
    message(FATAL_ERROR "UPDATE_BUILD_SCRIPT not set or missing: ${UPDATE_BUILD_SCRIPT}")
endif()

set(scratch_dir "${CMAKE_CURRENT_BINARY_DIR}/build_updater_test_tmp")
file(REMOVE_RECURSE "${scratch_dir}")
file(MAKE_DIRECTORY "${scratch_dir}")

# 1. Valid UTF-8 build.h (with Chinese comments) must increment PROGRAM_BUILD and PROGRAM_BUILD_S cleanly without BOM
file(WRITE "${scratch_dir}/build.h"
"// Build 41\n// build.h : 定义程序Build信息\n\n#ifndef _RES_BUILD_\n#define _RES_BUILD_\n\n#define PROGRAM_BUILD 41\n#define PROGRAM_BUILD_S \"41\"\n\n#endif\n")

execute_process(
    COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass -File "${UPDATE_BUILD_SCRIPT}" -Path "${scratch_dir}/build.h"
    RESULT_VARIABLE rc_ok
)
if (NOT rc_ok EQUAL 0)
    message(FATAL_ERROR "Expected update_build.ps1 to succeed on valid build.h, got exit ${rc_ok}")
endif()

file(READ "${scratch_dir}/build.h" updated_content)
if (NOT updated_content MATCHES "#define PROGRAM_BUILD 42" OR NOT updated_content MATCHES "#define PROGRAM_BUILD_S \"42\"")
    message(FATAL_ERROR "Unexpected updated build.h contents:\n${updated_content}")
endif()
if (NOT updated_content MATCHES "定义程序Build信息")
    message(FATAL_ERROR "Expected UTF-8 Chinese comment in updated build.h, got:\n${updated_content}")
endif()

file(READ "${scratch_dir}/build.h" updated_hex LIMIT 3 HEX)
if (updated_hex STREQUAL "efbbbf")
    message(FATAL_ERROR "Expected updated build.h without UTF-8 BOM, got BOM prefix")
endif()

file(GLOB leftover_tmps "${scratch_dir}/.*tmp*")
if (leftover_tmps)
    message(FATAL_ERROR "Expected no leftover temporary files, found: ${leftover_tmps}")
endif()

# 2. Corrupt build.h must fail non-zero and leave the existing file unchanged
set(corrupt_text "// corrupted build file\n#define OTHER_MACRO 1\n")
file(WRITE "${scratch_dir}/build.h" "${corrupt_text}")

execute_process(
    COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass -File "${UPDATE_BUILD_SCRIPT}" -Path "${scratch_dir}/build.h"
    RESULT_VARIABLE rc_bad
    OUTPUT_QUIET
    ERROR_QUIET
)
if (rc_bad EQUAL 0)
    message(FATAL_ERROR "Expected update_build.ps1 to fail on corrupt build.h, but it exited 0")
endif()

file(READ "${scratch_dir}/build.h" after_bad_content)
if (NOT "${after_bad_content}" STREQUAL "${corrupt_text}")
    message(FATAL_ERROR "Corrupt build.h should remain unmodified on error")
endif()

# 3. Non-UTF-8 (GBK) build.h must fail non-zero and leave bytes unmodified
execute_process(
    COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -Command
        "[System.IO.File]::WriteAllBytes('gbk_build.h', [byte[]](0x2F,0x2F,0x20,0xD6,0xD0,0xCE,0xC4,0x0A,0x23,0x64,0x65,0x66,0x69,0x6E,0x65,0x20,0x50,0x52,0x4F,0x47,0x52,0x41,0x4D,0x5F,0x42,0x55,0x49,0x4C,0x44,0x20,0x34,0x31,0x0A))"
    WORKING_DIRECTORY "${scratch_dir}"
    RESULT_VARIABLE rc_gbk_write
)
if (NOT rc_gbk_write EQUAL 0)
    message(FATAL_ERROR "Failed to create GBK test fixture")
endif()

file(READ "${scratch_dir}/gbk_build.h" gbk_before_hex HEX)
execute_process(
    COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass -File "${UPDATE_BUILD_SCRIPT}" -Path "${scratch_dir}/gbk_build.h"
    RESULT_VARIABLE rc_gbk
    OUTPUT_QUIET
    ERROR_QUIET
)
if (rc_gbk EQUAL 0)
    message(FATAL_ERROR "Expected update_build.ps1 to reject invalid UTF-8 (GBK) build.h")
endif()
file(READ "${scratch_dir}/gbk_build.h" gbk_after_hex HEX)
if (NOT "${gbk_after_hex}" STREQUAL "${gbk_before_hex}")
    message(FATAL_ERROR "Invalid UTF-8 build.h should remain unmodified on error")
endif()

# 4. Missing build.h must fail non-zero
execute_process(
    COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass -File "${UPDATE_BUILD_SCRIPT}" -Path "${scratch_dir}/missing_build.h"
    RESULT_VARIABLE rc_missing
    OUTPUT_QUIET
    ERROR_QUIET
)
if (rc_missing EQUAL 0)
    message(FATAL_ERROR "Expected update_build.ps1 to fail on missing build.h")
endif()

file(REMOVE_RECURSE "${scratch_dir}")
message(STATUS "build_updater_tests passed.")

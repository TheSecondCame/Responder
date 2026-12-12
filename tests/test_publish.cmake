cmake_minimum_required(VERSION 3.20)

if (NOT DEFINED POWERSHELL_EXECUTABLE OR NOT EXISTS "${POWERSHELL_EXECUTABLE}")
    message(FATAL_ERROR "POWERSHELL_EXECUTABLE not set or missing: ${POWERSHELL_EXECUTABLE}")
endif()
if (NOT DEFINED PUBLISH_SCRIPT OR NOT EXISTS "${PUBLISH_SCRIPT}")
    message(FATAL_ERROR "PUBLISH_SCRIPT not set or missing: ${PUBLISH_SCRIPT}")
endif()
if (NOT DEFINED TEST_EXE OR NOT EXISTS "${TEST_EXE}")
    message(FATAL_ERROR "TEST_EXE not set or missing: ${TEST_EXE}")
endif()

set(scratch_dir "${CMAKE_CURRENT_BINARY_DIR}/publish_test_tmp")
file(REMOVE_RECURSE "${scratch_dir}")
file(MAKE_DIRECTORY "${scratch_dir}")

set(dist_dir "${scratch_dir}/dist/Responder-x64")
set(zip_path "${scratch_dir}/dist/Responder-x64.zip")

# 1. Initial publish into dist_dir and zip_path
execute_process(
    COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass
        -File "${PUBLISH_SCRIPT}"
        -ExePath "${TEST_EXE}"
        -DistDir "${dist_dir}"
        -OutputPath "${zip_path}"
    RESULT_VARIABLE rc_first
)
if (NOT rc_first EQUAL 0)
    message(FATAL_ERROR "Initial publish failed with exit ${rc_first}")
endif()

if (NOT EXISTS "${dist_dir}/Server.exe" OR NOT EXISTS "${dist_dir}/assets/css/style.css" OR NOT EXISTS "${dist_dir}/data/ai.example.json" OR NOT EXISTS "${zip_path}")
    message(FATAL_ERROR "Initial publish missing expected output files under ${scratch_dir}")
endif()
if (EXISTS "${dist_dir}/assets/assets")
    message(FATAL_ERROR "Unexpected nested assets/assets directory after initial publish")
endif()

# 2. Populate runtime data & logs, stale asset, and modified deliverable files before republishing
set(ai_json_content "{\"enabled\":true,\"provider\":\"openai\",\"model\":\"gpt-4o-mini\",\"api_key\":\"local-test\"}\n")
set(problem_content "{\"id\":1,\"content\":\"Sample problem\",\"answer\":\"A\"}\n")
set(plist_content "{\"choice\":[1],\"completion\":[],\"info\":[]}\n")
set(comp_content "{\"name\":\"Match 1\",\"status\":\"ONGOING\"}\n")
set(ini_content "[Window]\nFollowLog=0\n")
set(log_content "2026-12-12 15:00:00 Server started\n")

file(WRITE "${dist_dir}/data/ai.json" "${ai_json_content}")
file(MAKE_DIRECTORY "${dist_dir}/data/problems")
file(WRITE "${dist_dir}/data/problems/choice_1.json" "${problem_content}")
file(WRITE "${dist_dir}/data/problems/problem_list.json" "${plist_content}")
file(MAKE_DIRECTORY "${dist_dir}/data/competitions/comp-guid-1")
file(WRITE "${dist_dir}/data/competitions/comp-guid-1/competition.json" "${comp_content}")
file(WRITE "${dist_dir}/data/desktop.ini" "${ini_content}")
file(WRITE "${dist_dir}/server.log" "${log_content}")
file(WRITE "${dist_dir}/assets/stale_obsolete.txt" "stale")
file(WRITE "${dist_dir}/data/ai.example.json" "{\"enabled\":true,\"stale\":true}\n")
file(WRITE "${dist_dir}/Server.exe" "outdated-exe-placeholder")

# 3. Republish to the same DistDir and OutputPath
execute_process(
    COMMAND "${POWERSHELL_EXECUTABLE}" -NoProfile -ExecutionPolicy Bypass
        -File "${PUBLISH_SCRIPT}"
        -ExePath "${TEST_EXE}"
        -DistDir "${dist_dir}"
        -OutputPath "${zip_path}"
    RESULT_VARIABLE rc_second
)
if (NOT rc_second EQUAL 0)
    message(FATAL_ERROR "Republish failed with exit ${rc_second}")
endif()

# 4. Verify runtime data/logs were preserved verbatim and release payload was refreshed
file(READ "${dist_dir}/data/ai.json" got_ai_json)
if (NOT "${got_ai_json}" STREQUAL "${ai_json_content}")
    message(FATAL_ERROR "data/ai.json was modified or deleted on republish")
endif()
file(READ "${dist_dir}/data/problems/choice_1.json" got_problem)
if (NOT "${got_problem}" STREQUAL "${problem_content}")
    message(FATAL_ERROR "data/problems/choice_1.json was modified or deleted on republish")
endif()
file(READ "${dist_dir}/data/problems/problem_list.json" got_plist)
if (NOT "${got_plist}" STREQUAL "${plist_content}")
    message(FATAL_ERROR "data/problems/problem_list.json was modified or deleted on republish")
endif()
file(READ "${dist_dir}/data/competitions/comp-guid-1/competition.json" got_comp)
if (NOT "${got_comp}" STREQUAL "${comp_content}")
    message(FATAL_ERROR "data/competitions/.../competition.json was modified or deleted on republish")
endif()
file(READ "${dist_dir}/data/desktop.ini" got_ini)
if (NOT "${got_ini}" STREQUAL "${ini_content}")
    message(FATAL_ERROR "data/desktop.ini was modified or deleted on republish")
endif()
file(READ "${dist_dir}/server.log" got_log)
if (NOT "${got_log}" STREQUAL "${log_content}")
    message(FATAL_ERROR "server.log was modified or deleted on republish")
endif()

if (EXISTS "${dist_dir}/assets/stale_obsolete.txt")
    message(FATAL_ERROR "Stale asset file should be cleaned when assets/ is refreshed")
endif()
if (EXISTS "${dist_dir}/assets/assets")
    message(FATAL_ERROR "Unexpected nested assets/assets directory after republish")
endif()

file(READ "${dist_dir}/data/ai.example.json" got_ai_example)
if ("${got_ai_example}" MATCHES "\"stale\":true")
    message(FATAL_ERROR "data/ai.example.json should be refreshed on republish")
endif()

file(SHA256 "${TEST_EXE}" expected_exe_sha)
file(SHA256 "${dist_dir}/Server.exe" actual_exe_sha)
if (NOT "${actual_exe_sha}" STREQUAL "${expected_exe_sha}")
    message(FATAL_ERROR "Server.exe was not refreshed on republish (expected ${expected_exe_sha}, got ${actual_exe_sha})")
endif()

# 5. Verify ZIP stays clean and excludes runtime data/logs
set(unzip_dir "${scratch_dir}/unzipped")
file(MAKE_DIRECTORY "${unzip_dir}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E tar xf "${zip_path}"
    WORKING_DIRECTORY "${unzip_dir}"
    RESULT_VARIABLE rc_unzip
)
if (NOT rc_unzip EQUAL 0)
    message(FATAL_ERROR "Failed to extract ${zip_path}")
endif()
if (NOT EXISTS "${unzip_dir}/Server.exe" OR NOT EXISTS "${unzip_dir}/assets/css/style.css" OR NOT EXISTS "${unzip_dir}/data/ai.example.json")
    message(FATAL_ERROR "Extracted ZIP missing expected release files")
endif()
if (EXISTS "${unzip_dir}/data/ai.json" OR EXISTS "${unzip_dir}/data/problems" OR EXISTS "${unzip_dir}/data/competitions" OR EXISTS "${unzip_dir}/data/desktop.ini" OR EXISTS "${unzip_dir}/server.log" OR EXISTS "${unzip_dir}/assets/stale_obsolete.txt")
    message(FATAL_ERROR "ZIP leaked runtime data, server.log, or stale assets from DistDir")
endif()

file(REMOVE_RECURSE "${scratch_dir}")
message(STATUS "publish_tests passed.")

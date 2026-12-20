cmake_minimum_required(VERSION 3.20)
project(ResponderTests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    foreach(cfg_var CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_RELEASE CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL)
        string(REGEX REPLACE "[/-]DNDEBUG" "" ${cfg_var} "${${cfg_var}}")
    endforeach()
endif()

enable_testing()

add_executable(regression_tests
    tests/regression_tests.cpp
    Server/Server.cpp
    Server/ai_client.cpp
    Server/ai_authoring.cpp
    Server/encoding.cpp
    Server/responder_request.cpp
    Server/responder_template.cpp
    Server/template_engine.cpp
    Server/responder_problem.cpp
    Server/problem_bank_service.cpp
    Server/media_service.cpp
    Server/bank_package.cpp
    Server/miniz.c
    Server/problem_review.cpp
    Server/responder_competition.cpp
    Server/competition_scoring.cpp
    Server/main_pages.cpp
    Server/problem_pages.cpp
    Server/competition_pages.cpp
    Server/functions.cpp
    Server/logging.cpp
)

target_include_directories(regression_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Server")
target_compile_definitions(regression_tests PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WINSOCK_DEPRECATED_NO_WARNINGS
    RESPONDER_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
)

if (MSVC)
    target_compile_options(regression_tests PRIVATE /utf-8 /EHsc /W3)
    set_source_files_properties(Server/miniz.c PROPERTIES COMPILE_OPTIONS "/utf-8;/W0")
endif()

target_link_libraries(regression_tests PRIVATE user32 ole32 ws2_32 advapi32 bcrypt iphlpapi winhttp)

add_test(
    NAME cpp_regression_tests
    COMMAND regression_tests
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
set_tests_properties(cpp_regression_tests PROPERTIES TIMEOUT 120)

option(RESPONDER_REQUIRE_NODE_TESTS "Fail CMake configure if Node.js is unavailable for JS flow tests" ON)
find_program(NODE_EXECUTABLE NAMES node)
if (NODE_EXECUTABLE)
    add_test(
        NAME js_display_flow_tests
        COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/display_flow_test.js"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    set_tests_properties(js_display_flow_tests PROPERTIES TIMEOUT 60)
    add_test(NAME js_authoring_tests
        COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/authoring_test.js")
    set_tests_properties(js_authoring_tests PROPERTIES TIMEOUT 30)

    add_test(
        NAME js_editor_core_tests
        COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/editor_core_test.js"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    set_tests_properties(js_editor_core_tests PROPERTIES TIMEOUT 60)
else()
    if (RESPONDER_REQUIRE_NODE_TESTS)
        message(FATAL_ERROR "Node.js executable not found; cannot register js_display_flow_tests.")
    else()
        message(WARNING "Node.js not found: js_display_flow_tests will NOT run (set -DRESPONDER_REQUIRE_NODE_TESTS=ON to require it).")
    endif()
endif()

find_program(POWERSHELL_EXECUTABLE NAMES pwsh powershell)
if (POWERSHELL_EXECUTABLE)
    add_test(
        NAME build_updater_tests
        COMMAND "${CMAKE_COMMAND}"
            "-DPOWERSHELL_EXECUTABLE=${POWERSHELL_EXECUTABLE}"
            "-DUPDATE_BUILD_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/scripts/update_build.ps1"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_build_updater.cmake"
    )
    set_tests_properties(build_updater_tests PROPERTIES TIMEOUT 30)

    add_test(
        NAME publish_tests
        COMMAND "${CMAKE_COMMAND}"
            "-DPOWERSHELL_EXECUTABLE=${POWERSHELL_EXECUTABLE}"
            "-DPUBLISH_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/scripts/publish.ps1"
            "-DTEST_EXE=$<TARGET_FILE:regression_tests>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_publish.cmake"
    )
    set_tests_properties(publish_tests PROPERTIES TIMEOUT 60)
elseif (WIN32)
    message(FATAL_ERROR "PowerShell executable not found; cannot register build_updater_tests and publish_tests.")
endif()

add_executable(authoring_schema_tests tests/authoring_schema.cpp)
target_include_directories(authoring_schema_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Server")
if(MSVC)
    target_compile_options(authoring_schema_tests PRIVATE /utf-8 /EHsc /W3)
endif()
add_test(NAME authoring_schema_tests COMMAND authoring_schema_tests)

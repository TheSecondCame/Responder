cmake_minimum_required(VERSION 3.20)
project(ResponderTests LANGUAGES CXX)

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
    Server/encoding.cpp
    Server/responder_request.cpp
    Server/responder_template.cpp
    Server/template_engine.cpp
    Server/responder_problem.cpp
    Server/problem_bank_service.cpp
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
)

if (MSVC)
    target_compile_options(regression_tests PRIVATE /utf-8 /EHsc /W3)
endif()

target_link_libraries(regression_tests PRIVATE user32 ole32 ws2_32 advapi32)

add_test(NAME cpp_regression_tests COMMAND regression_tests)

find_program(NODE_EXECUTABLE NAMES node)
if (NODE_EXECUTABLE)
    add_test(
        NAME js_display_flow_tests
        COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/display_flow_test.js"
    )
endif()

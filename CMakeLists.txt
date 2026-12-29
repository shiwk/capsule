cmake_minimum_required(VERSION 3.14)
project(capsule VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CAPSULE_BUILD_TESTS "Build the Capsule smoke test" ON)

find_package(Threads REQUIRED)

add_library(capsule_core INTERFACE)
target_include_directories(capsule_core INTERFACE include)
target_link_libraries(capsule_core INTERFACE Threads::Threads)

add_library(capsule_artifact STATIC src/artifact.cpp)
target_include_directories(capsule_artifact PUBLIC include)
target_link_libraries(capsule_artifact PUBLIC capsule_core)

add_library(capsule_secret STATIC src/secret.cpp)
target_include_directories(capsule_secret PUBLIC include)
target_link_libraries(capsule_secret PUBLIC capsule_core)

add_library(capsule_process STATIC src/process_runner.cpp)
target_include_directories(capsule_process PUBLIC include)
target_link_libraries(capsule_process PUBLIC capsule_core)

add_library(capsule_agent STATIC
    src/agent.cpp
    src/process_agent_runtime.cpp
)
target_include_directories(capsule_agent PUBLIC include)
target_link_libraries(capsule_agent
    PUBLIC
        capsule_core
        capsule_process
)

add_library(capsule_sandbox STATIC src/sandbox.cpp)
target_include_directories(capsule_sandbox PUBLIC include)
target_link_libraries(capsule_sandbox
    PUBLIC
        capsule_core
        capsule_process
)

add_library(capsule INTERFACE)
target_link_libraries(capsule
    INTERFACE
        capsule_core
        capsule_agent
        capsule_artifact
        capsule_secret
        capsule_process
        capsule_sandbox
)

if(CAPSULE_BUILD_TESTS)
    enable_testing()
    add_executable(capsule_smoke tests/capsule_smoke.cpp)
    target_link_libraries(capsule_smoke PRIVATE capsule)
    add_test(NAME capsule_smoke COMMAND capsule_smoke)

    add_executable(capsule_io_test tests/capsule_io_test.cpp)
    target_link_libraries(capsule_io_test PRIVATE capsule)
    add_test(NAME capsule_io_test COMMAND capsule_io_test)

    add_executable(capsule_sandbox_test tests/capsule_sandbox_test.cpp)
    target_link_libraries(capsule_sandbox_test PRIVATE capsule)
    add_test(NAME capsule_sandbox_test COMMAND capsule_sandbox_test)

    add_executable(capsule_usage_test tests/capsule_usage_test.cpp)
    target_link_libraries(capsule_usage_test PRIVATE capsule)
    add_test(NAME capsule_usage_test COMMAND capsule_usage_test)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(
            NAME capsule_claude_worker
            COMMAND ${Python3_EXECUTABLE} -m unittest discover
                    -s ${CMAKE_CURRENT_SOURCE_DIR}/adapters/claude_code
                    -p "test_*.py" -v
        )
        add_test(
            NAME capsule_codex_worker
            COMMAND ${Python3_EXECUTABLE} -m unittest discover
                    -s ${CMAKE_CURRENT_SOURCE_DIR}/adapters/codex
                    -p "test_*.py" -v
        )
    endif()
endif()
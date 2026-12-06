cmake_minimum_required(VERSION 3.20)
project(BuildFlow LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "BuildFlow requires Linux. Configure it from a Linux shell.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_compile_options(-Wall -Wextra -Wpedantic)

option(BUILDFLOW_SANITIZE "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(BUILDFLOW_TSAN "Enable ThreadSanitizer" OFF)
if(BUILDFLOW_SANITIZE AND BUILDFLOW_TSAN)
    message(FATAL_ERROR "Configure ASan/UBSan and TSan in separate build directories")
endif()
if(BUILDFLOW_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
elseif(BUILDFLOW_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

add_library(buildflow_core
    src/cache/compile_key.cpp
    src/cache/gcc_probe.cpp
    src/cache/local_cache.cpp
    src/cache/object_store.cpp
    src/cache/sha256.cpp
    src/graph/task_graph.cpp
    src/graph/compilation_database.cpp
    src/executor/local.cpp
    src/net/attempts.cpp
    src/net/coordinator.cpp
    src/net/transport.cpp
    src/net/worker.cpp
    src/scheduler/profile.cpp
    src/scheduler/scheduler.cpp
    src/scanner/depfile.cpp
)
target_include_directories(buildflow_core PUBLIC src)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
target_link_libraries(buildflow_core PUBLIC Threads::Threads)
target_link_libraries(buildflow_core PRIVATE OpenSSL::Crypto)
add_executable(buildflow src/main.cpp)
target_link_libraries(buildflow PRIVATE buildflow_core)

include(CTest)
if(BUILD_TESTING)
    find_package(GTest REQUIRED)
    add_executable(buildflow_tests
        tests/attempts_test.cpp
        tests/compile_key_test.cpp
        tests/task_graph_test.cpp
        tests/depfile_test.cpp
        tests/scheduler_test.cpp
        tests/worker_transport_test.cpp
    )
    target_link_libraries(buildflow_tests PRIVATE buildflow_core GTest::gtest_main)
    include(GoogleTest)
    gtest_discover_tests(buildflow_tests DISCOVERY_MODE PRE_TEST)
    add_test(NAME cli_build COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_build.sh $<TARGET_FILE:buildflow>)
    set_tests_properties(cli_build PROPERTIES TIMEOUT 60)
    add_test(NAME cache_build COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/cache_build.sh $<TARGET_FILE:buildflow>)
    set_tests_properties(cache_build PROPERTIES TIMEOUT 120)
    add_test(NAME worker_recovery COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/examples/worker_recovery.sh
        $<TARGET_FILE:buildflow> --check)
    set_tests_properties(worker_recovery PROPERTIES TIMEOUT 60)
endif()

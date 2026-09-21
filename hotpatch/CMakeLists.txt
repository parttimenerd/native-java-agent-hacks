cmake_minimum_required(VERSION 3.21)
project(hotpatch_tests CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

enable_testing()

include(FetchContent)

# ── spdlog ────────────────────────────────────────────────────────────────────
FetchContent_Declare(spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.14.1
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(spdlog)

# ── doctest ───────────────────────────────────────────────────────────────────
FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG        v2.4.11
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(doctest)

# ── JNI / JVMTI headers ───────────────────────────────────────────────────────
find_package(JNI REQUIRED)

# ── Sanitizer option ──────────────────────────────────────────────────────────
option(HP_SANITIZE "Enable address and undefined-behaviour sanitizers" OFF)
if(HP_SANITIZE)
    if(APPLE)
        add_compile_options(-fsanitize=undefined)
        add_link_options(-fsanitize=undefined)
    else()
        add_compile_options(-fsanitize=address,undefined)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

set(HP_COMMON_FLAGS
    -Wall -Wextra -DHP_USE_SPDLOG
    -I${CMAKE_CURRENT_SOURCE_DIR}/..)

# Helper: add JNI include dirs to a target (JNI_INCLUDE_DIRS is a CMake list,
# not colon-separated — must use target_include_directories, not -I flags).
function(hp_target_jni tgt)
    foreach(inc IN LISTS JNI_INCLUDE_DIRS)
        target_include_directories(${tgt} PRIVATE ${inc})
    endforeach()
endfunction()

# ── Standalone tests (no JVM) ─────────────────────────────────────────────────
set(HP_STANDALONE_SRCS
    tests/test_platform.cpp
    tests/test_symbol.cpp
    tests/test_vtable.cpp
    tests/test_inline.cpp
    tests/test_agent_context.cpp
    tests/test_robustness.cpp
    tests/test_logging.cpp)

add_executable(hotpatch_standalone_tests ${HP_STANDALONE_SRCS})
target_compile_options(hotpatch_standalone_tests PRIVATE ${HP_COMMON_FLAGS} -O1)
target_include_directories(hotpatch_standalone_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR}/doctest)
hp_target_jni(hotpatch_standalone_tests)
target_link_libraries(hotpatch_standalone_tests PRIVATE spdlog::spdlog)
add_test(NAME hotpatch_standalone COMMAND hotpatch_standalone_tests LABELS standalone)

# ── ASan standalone tests ─────────────────────────────────────────────────────
if(NOT HP_SANITIZE)
    add_executable(hotpatch_standalone_tests_asan ${HP_STANDALONE_SRCS})
    if(APPLE)
        target_compile_options(hotpatch_standalone_tests_asan PRIVATE
            ${HP_COMMON_FLAGS} -O1 -fsanitize=undefined)
        target_link_options(hotpatch_standalone_tests_asan PRIVATE
            -fsanitize=undefined)
    else()
        target_compile_options(hotpatch_standalone_tests_asan PRIVATE
            ${HP_COMMON_FLAGS} -O1 -fsanitize=address,undefined)
        target_link_options(hotpatch_standalone_tests_asan PRIVATE
            -fsanitize=address,undefined)
    endif()
    target_include_directories(hotpatch_standalone_tests_asan PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR}/doctest)
    hp_target_jni(hotpatch_standalone_tests_asan)
    target_link_libraries(hotpatch_standalone_tests_asan PRIVATE spdlog::spdlog)
    add_test(NAME hotpatch_standalone_asan COMMAND hotpatch_standalone_tests_asan LABELS standalone)
endif()

# ── Agent tests (JVM-mode shared library) ────────────────────────────────────
if(JNI_FOUND)
    set(HP_AGENT_SRCS
        tests/test_vtable.cpp
        tests/test_inline.cpp
        tests/test_agent_context.cpp
        tests/test_robustness.cpp
        tests/test_logging.cpp
        tests/test_agent.cpp)

    add_library(hotpatch_agent_tests SHARED ${HP_AGENT_SRCS})
    target_compile_options(hotpatch_agent_tests PRIVATE
        ${HP_COMMON_FLAGS} -O1 -DHOTPATCH_TEST_AGENT)
    target_include_directories(hotpatch_agent_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR}/doctest)
    hp_target_jni(hotpatch_agent_tests)
    target_link_libraries(hotpatch_agent_tests PRIVATE spdlog::spdlog)
    if(APPLE)
        target_link_options(hotpatch_agent_tests PRIVATE -dynamiclib -undefined dynamic_lookup)
    else()
        target_link_options(hotpatch_agent_tests PRIVATE -shared -fPIC)
    endif()

    find_program(JAVA_EXECUTABLE java REQUIRED)
    add_test(NAME hotpatch_agent
        COMMAND ${JAVA_EXECUTABLE}
            -agentpath:$<TARGET_FILE:hotpatch_agent_tests>
            -version
        LABELS agent)
    set_tests_properties(hotpatch_agent PROPERTIES
        PASS_REGULAR_EXPRESSION "\\[PASS\\]"
        FAIL_REGULAR_EXPRESSION "\\[FAIL\\]")
endif()

# ── Benchmark ─────────────────────────────────────────────────────────────────
if(JNI_FOUND)
    add_library(hotpatch_bench SHARED hotpatch_bench.cpp)
    target_compile_options(hotpatch_bench PRIVATE ${HP_COMMON_FLAGS} -O2)
    target_include_directories(hotpatch_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    hp_target_jni(hotpatch_bench)
    target_link_libraries(hotpatch_bench PRIVATE spdlog::spdlog)
    if(APPLE)
        target_link_options(hotpatch_bench PRIVATE -dynamiclib -undefined dynamic_lookup)
    else()
        target_link_options(hotpatch_bench PRIVATE -shared -fPIC)
    endif()
endif()

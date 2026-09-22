cmake_minimum_required(VERSION 3.21)
# CMake 4.x removed compatibility shims for cmake_minimum_required < 3.5 in
# third-party FetchContent dependencies (doctest uses VERSION 2.8). Override
# the minimum so older sub-project CMakeLists files are still accepted.
if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.0")
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()
project(hotpatch_tests CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

enable_testing()

include(FetchContent)

# Silence libc++ char8_t deprecation noise from bundled fmt in spdlog on
# newer Apple SDKs. This only affects fmt's internal char8_t support path.
set(FMT_USE_CHAR8_T OFF CACHE BOOL "Disable fmt char8_t support for hotpatch builds" FORCE)

# ── spdlog ────────────────────────────────────────────────────────────────────
# Force -fPIC so spdlog's static archive can be linked into shared libraries
# (the agent_tests and bench targets) on Linux.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
FetchContent_Declare(spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.14.1
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(spdlog)
if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(spdlog PRIVATE -Wno-deprecated-declarations)
endif()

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

set(HP_SPDLOG_WARNING_SUPPRESSIONS)
if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    list(APPEND HP_SPDLOG_WARNING_SUPPRESSIONS -Wno-deprecated-declarations)
endif()

# Helper: add JNI include dirs to a target (JNI_INCLUDE_DIRS is a CMake list,
# not colon-separated — must use target_include_directories, not -I flags).
function(hp_target_jni tgt)
    foreach(inc IN LISTS JNI_INCLUDE_DIRS)
        target_include_directories(${tgt} PRIVATE ${inc})
    endforeach()
endfunction()

add_library(hotpatch_inline_target SHARED tests/fixtures/inline_target.cpp)
target_compile_options(hotpatch_inline_target PRIVATE -O1 -Wall -Wextra)
set_target_properties(hotpatch_inline_target PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

add_library(hotpatch_vtable_target SHARED tests/fixtures/vtable_target.cpp)
target_compile_options(hotpatch_vtable_target PRIVATE -O1 -Wall -Wextra)
set_target_properties(hotpatch_vtable_target PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

if(APPLE)
    foreach(hp_test_dylib hotpatch_inline_target hotpatch_vtable_target hotpatch_agent_tests)
        if(TARGET ${hp_test_dylib})
            set_target_properties(${hp_test_dylib} PROPERTIES
                BUILD_WITH_INSTALL_RPATH ON
                INSTALL_NAME_DIR "${CMAKE_BINARY_DIR}")
        endif()
    endforeach()
endif()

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
target_compile_options(hotpatch_standalone_tests PRIVATE ${HP_SPDLOG_WARNING_SUPPRESSIONS})
target_compile_definitions(hotpatch_standalone_tests PRIVATE
    HP_INLINE_FIXTURE_PATH="$<TARGET_FILE:hotpatch_inline_target>"
    HP_VTABLE_FIXTURE_PATH="$<TARGET_FILE:hotpatch_vtable_target>")
target_include_directories(hotpatch_standalone_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR})
hp_target_jni(hotpatch_standalone_tests)
target_link_libraries(hotpatch_standalone_tests PRIVATE spdlog::spdlog hotpatch_inline_target hotpatch_vtable_target)
if(APPLE)
    set_target_properties(hotpatch_standalone_tests PROPERTIES
        BUILD_RPATH "${CMAKE_BINARY_DIR}")
endif()
add_test(NAME hotpatch_standalone COMMAND hotpatch_standalone_tests)
set_tests_properties(hotpatch_standalone PROPERTIES LABELS standalone)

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
    target_compile_options(hotpatch_standalone_tests_asan PRIVATE ${HP_SPDLOG_WARNING_SUPPRESSIONS})
    target_compile_definitions(hotpatch_standalone_tests_asan PRIVATE
        HP_INLINE_FIXTURE_PATH="$<TARGET_FILE:hotpatch_inline_target>"
        HP_VTABLE_FIXTURE_PATH="$<TARGET_FILE:hotpatch_vtable_target>")
    target_include_directories(hotpatch_standalone_tests_asan PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR})
    hp_target_jni(hotpatch_standalone_tests_asan)
    target_link_libraries(hotpatch_standalone_tests_asan PRIVATE spdlog::spdlog hotpatch_inline_target hotpatch_vtable_target)
    if(APPLE)
        set_target_properties(hotpatch_standalone_tests_asan PROPERTIES
            BUILD_RPATH "${CMAKE_BINARY_DIR}")
    endif()
    add_test(NAME hotpatch_standalone_asan COMMAND hotpatch_standalone_tests_asan)
    set_tests_properties(hotpatch_standalone_asan PROPERTIES LABELS standalone)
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
    set_target_properties(hotpatch_agent_tests PROPERTIES
        PREFIX ""
        OUTPUT_NAME "hotpatch_agent_tests"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    target_compile_options(hotpatch_agent_tests PRIVATE
        ${HP_COMMON_FLAGS} -O1 -DHOTPATCH_TEST_AGENT)
    target_compile_options(hotpatch_agent_tests PRIVATE ${HP_SPDLOG_WARNING_SUPPRESSIONS})
    target_include_directories(hotpatch_agent_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${doctest_SOURCE_DIR})
    hp_target_jni(hotpatch_agent_tests)
    target_link_libraries(hotpatch_agent_tests PRIVATE spdlog::spdlog)
    if(APPLE)
        target_link_options(hotpatch_agent_tests PRIVATE -dynamiclib -undefined dynamic_lookup)
        set_target_properties(hotpatch_agent_tests PROPERTIES
            BUILD_WITH_INSTALL_RPATH ON
            INSTALL_NAME_DIR "${CMAKE_BINARY_DIR}")
    else()
        target_link_options(hotpatch_agent_tests PRIVATE -shared -fPIC)
    endif()

    find_program(JAVA_EXECUTABLE java REQUIRED)
    add_test(NAME hotpatch_agent
        COMMAND ${JAVA_EXECUTABLE}
            -agentpath:$<TARGET_FILE:hotpatch_agent_tests>
            -version)
    set_tests_properties(hotpatch_agent PROPERTIES
        LABELS agent
        PASS_REGULAR_EXPRESSION "\\[PASS\\]"
        FAIL_REGULAR_EXPRESSION "\\[FAIL\\]")
endif()

# ── Benchmark ─────────────────────────────────────────────────────────────────
if(JNI_FOUND)
    add_library(hotpatch_bench SHARED hotpatch_bench.cpp)
    target_compile_options(hotpatch_bench PRIVATE ${HP_COMMON_FLAGS} -O2)
    target_compile_options(hotpatch_bench PRIVATE ${HP_SPDLOG_WARNING_SUPPRESSIONS})
    target_include_directories(hotpatch_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    hp_target_jni(hotpatch_bench)
    target_link_libraries(hotpatch_bench PRIVATE spdlog::spdlog)
    if(APPLE)
        target_link_options(hotpatch_bench PRIVATE -dynamiclib -undefined dynamic_lookup)
    else()
        target_link_options(hotpatch_bench PRIVATE -shared -fPIC)
    endif()
endif()

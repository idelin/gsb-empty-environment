cmake_minimum_required(VERSION 3.16)
project(tailer_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TAILER_BUILD_TESTS "Build tailer unit tests" ON)
option(TAILER_BUILD_EXAMPLES "Build tailer examples" ON)

# Strict, warning-free build with the mandated flag set.
function(tailer_apply_strict_flags target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE
            -std=c++17 -Wall -Wextra -Wconversion -Werror)
        target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    endif()
endfunction()

add_library(tailer STATIC src/tailer.cpp)
target_include_directories(tailer PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(tailer PUBLIC cxx_std_17)
# The library uses POSIX file APIs (pread/pwrite/fsync/stat); expose the
# feature macro to consumers that include the installed headers.
target_compile_definitions(tailer PUBLIC _GNU_SOURCE)
set_target_properties(tailer PROPERTIES POSITION_INDEPENDENT_CODE ON)
tailer_apply_strict_flags(tailer)

if(TAILER_BUILD_TESTS)
    enable_testing()
    add_executable(tailer_tests
        tests/test_main.cpp
        tests/test_core.cpp
        tests/test_multiline.cpp
        tests/test_ack.cpp
        tests/test_rotation.cpp
        tests/test_truncate.cpp
        tests/test_recovery.cpp
        tests/test_ring_tier.cpp
    )
    target_include_directories(tailer_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(tailer_tests PRIVATE tailer)
    tailer_apply_strict_flags(tailer_tests)
    add_test(NAME tailer_tests COMMAND tailer_tests)
endif()

if(TAILER_BUILD_EXAMPLES)
    add_executable(tailer_demo examples/basic_tail.cpp)
    target_link_libraries(tailer_demo PRIVATE tailer)
    tailer_apply_strict_flags(tailer_demo)
endif()

install(TARGETS tailer EXPORT tailerTargets
        ARCHIVE DESTINATION lib
        LIBRARY DESTINATION lib
        RUNTIME DESTINATION bin)
install(DIRECTORY include/tailer DESTINATION include)
install(EXPORT tailerTargets
        NAMESPACE tailer::
        FILE tailerConfig.cmake
        DESTINATION lib/cmake/tailer)

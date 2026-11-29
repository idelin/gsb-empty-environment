cmake_minimum_required(VERSION 3.16)
project(w30_ef8ff4b004 LANGUAGES CXX)

add_library(selinux_policy_guard INTERFACE)
target_include_directories(selinux_policy_guard INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(selinux_policy_guard INTERFACE cxx_std_17)
target_compile_options(selinux_policy_guard INTERFACE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(selinux_policy_guard_tests tests/test_policy.cpp)
target_link_libraries(selinux_policy_guard_tests PRIVATE selinux_policy_guard)
target_include_directories(selinux_policy_guard_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
set_target_properties(selinux_policy_guard_tests PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

add_test(NAME selinux_policy_guard_tests COMMAND selinux_policy_guard_tests)

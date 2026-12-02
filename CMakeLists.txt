cmake_minimum_required(VERSION 3.16)
project(seccomp_bpf CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(seccomp_bpf STATIC src/seccomp_bpf.cpp)
target_include_directories(seccomp_bpf PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(seccomp_bpf PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(seccomp_bpf_tests tests/test_seccomp_bpf.cpp)
target_link_libraries(seccomp_bpf_tests PRIVATE seccomp_bpf)
target_compile_options(seccomp_bpf_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME seccomp_bpf_tests COMMAND seccomp_bpf_tests)

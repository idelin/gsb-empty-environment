cmake_minimum_required(VERSION 3.16)
project(w02_e27f9a809e CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The library is held to the exact strict warning contract required by the
# admission service: -std=c++17 -Wall -Wextra -Wconversion -Werror.
set(SECCOMP_STRICT_FLAGS -Wall -Wextra -Wconversion -Werror)

set(SECCOMP_LIB_SOURCES
  src/raw_parser.cpp
  src/interpreter.cpp
  src/syscall_table.cpp
  src/bpf_common.cpp
  src/structural.cpp
  src/symbolic.cpp
  src/verifier.cpp
)

add_library(seccomp_verifier STATIC ${SECCOMP_LIB_SOURCES})
target_include_directories(seccomp_verifier PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(seccomp_verifier PRIVATE ${SECCOMP_STRICT_FLAGS})

add_executable(seccomp_verifier_tests tests/test_verifier.cpp)
target_link_libraries(seccomp_verifier_tests PRIVATE seccomp_verifier)
target_compile_options(seccomp_verifier_tests PRIVATE ${SECCOMP_STRICT_FLAGS})

add_executable(seccomp_scan tools/seccomp_scan.cpp)
target_link_libraries(seccomp_scan PRIVATE seccomp_verifier)
target_compile_options(seccomp_scan PRIVATE ${SECCOMP_STRICT_FLAGS})

add_executable(seccomp_example examples/basic_usage.cpp)
target_link_libraries(seccomp_example PRIVATE seccomp_verifier)
target_compile_options(seccomp_example PRIVATE ${SECCOMP_STRICT_FLAGS})

enable_testing()
add_test(NAME seccomp_verifier_unit_tests
         COMMAND seccomp_verifier_tests)

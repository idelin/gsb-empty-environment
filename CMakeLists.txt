cmake_minimum_required(VERSION 3.16)
project(pcapng_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Strict warning profile mandated by the security audit requirement.
add_library(pcapng_audit
    src/pcapng_audit.cpp
    src/sha256.cpp
)
target_include_directories(pcapng_audit
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(pcapng_audit PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_executable(pcapng_audit_tests
    tests/test_pcapng_audit.cpp
)
target_link_libraries(pcapng_audit_tests PRIVATE pcapng_audit)
target_compile_options(pcapng_audit_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror
)
add_test(NAME pcapng_audit_tests COMMAND pcapng_audit_tests)

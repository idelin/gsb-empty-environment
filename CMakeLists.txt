cmake_minimum_required(VERSION 3.16)
project(w29_98531c424c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ---------------------------------------------------------------------------
# libzfsv: embeddable OpenZFS vdev forensic verification static library.
# Zero third-party dependencies (Fletcher-4 and SHA-256 implemented in-tree).
# ---------------------------------------------------------------------------
add_library(zfsv STATIC
    src/blkptr.cpp
    src/eck.cpp
    src/fletcher.cpp
    src/sha256.cpp
    src/types.cpp
    src/uberblock.cpp
    src/verifier.cpp
)
target_include_directories(zfsv PUBLIC include)
if(MSVC)
    target_compile_options(zfsv PRIVATE /W4 /WX)
else()
    target_compile_options(zfsv PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

# ---------------------------------------------------------------------------
# Unit tests (self-contained harness, no external test framework).
# ---------------------------------------------------------------------------
enable_testing()
add_executable(zfsv_tests
    tests/main.cpp
    tests/fixture.cpp
    tests/test_fletcher.cpp
    tests/test_sha256.cpp
    tests/test_blkptr.cpp
    tests/test_uberblock.cpp
    tests/test_verifier.cpp
)
target_link_libraries(zfsv_tests PRIVATE zfsv)
target_include_directories(zfsv_tests PRIVATE tests)
if(MSVC)
    target_compile_options(zfsv_tests PRIVATE /W4 /WX)
else()
    target_compile_options(zfsv_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()
add_test(NAME zfsv_tests COMMAND zfsv_tests)

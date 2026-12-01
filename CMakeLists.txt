cmake_minimum_required(VERSION 3.16)
project(sshv CXX)

# When the compiler is reached through a symlink/shim (common in managed
# build environments), prefer the archiver/ranlib from the same real toolchain
# directory so static archives do not invoke an unusable xcode-select shim.
get_filename_component(SSHV_CXX_COMPILER_REAL "${CMAKE_CXX_COMPILER}" REALPATH)
get_filename_component(SSHV_TOOLCHAIN_BIN_DIR "${SSHV_CXX_COMPILER_REAL}" DIRECTORY)
if(EXISTS "${SSHV_TOOLCHAIN_BIN_DIR}/ar")
    set(CMAKE_AR "${SSHV_TOOLCHAIN_BIN_DIR}/ar" CACHE FILEPATH "Static archive archiver" FORCE)
endif()
if(EXISTS "${SSHV_TOOLCHAIN_BIN_DIR}/ranlib")
    set(CMAKE_RANLIB "${SSHV_TOOLCHAIN_BIN_DIR}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The library and its tests must build with the mandated zero-warning flags.
set(SSHV_WARNING_FLAGS
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_library(sshv STATIC
    src/error.cpp
    src/version.cpp
    src/packet.cpp
    src/namelist.cpp
    src/policy.cpp
    src/kexinit.cpp
    src/strict_kex.cpp
    src/inspector.cpp
)

target_include_directories(sshv PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(sshv PRIVATE ${SSHV_WARNING_FLAGS})

# Position-independent so the static archive can also be embedded into a
# shared data-plane component if desired.
set_target_properties(sshv PROPERTIES POSITION_INDEPENDENT_CODE ON)

enable_testing()

add_executable(sshv_tests
    tests/test_sshv.cpp
)
target_link_libraries(sshv_tests PRIVATE sshv)
target_compile_options(sshv_tests PRIVATE ${SSHV_WARNING_FLAGS})

add_test(NAME sshv_unit_tests COMMAND sshv_tests)

# Embedding example (also exercises the public headers against libsshv.a).
add_executable(sshv_example examples/basic_verify.cpp)
target_link_libraries(sshv_example PRIVATE sshv)
target_compile_options(sshv_example PRIVATE ${SSHV_WARNING_FLAGS})

# Convenience target: run the full verification suite.
add_custom_target(check COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS sshv_tests sshv_example
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

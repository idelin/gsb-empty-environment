cmake_minimum_required(VERSION 3.16)
project(eigrp_sec_guard CXX)

# On some macOS setups /usr/bin/ar is the xcode-select shim which fails when
# no active developer directory is configured. Prefer the real Command Line
# Tools archiver when present. Other platforms keep the default toolchain.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH
        "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH
            "Ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(eigrpsec STATIC
    src/sha256.cpp
    src/checksum.cpp
    src/address.cpp
    src/packet.cpp
    src/auth_tlv.cpp
    src/result.cpp
    src/keychain.cpp
    src/kvalues.cpp
    src/authenticator.cpp
    src/neighbor.cpp
)

target_include_directories(eigrpsec PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(eigrpsec PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()

add_executable(eigrp_tests
    tests/test_framework.hpp
    tests/main.cpp
    tests/test_crypto.cpp
    tests/test_wire.cpp
    tests/test_auth.cpp
    tests/test_adjacency.cpp
)
target_link_libraries(eigrp_tests PRIVATE eigrpsec)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(eigrp_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()
add_test(NAME unit_tests COMMAND eigrp_tests)

add_executable(eigrp_demo examples/attack_demo.cpp)
target_link_libraries(eigrp_demo PRIVATE eigrpsec)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(eigrp_demo PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()
add_test(NAME attack_demo COMMAND eigrp_demo)

add_custom_target(run_unit_tests
    COMMAND eigrp_tests
    DEPENDS eigrp_tests
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running EIGRP security unit tests"
)

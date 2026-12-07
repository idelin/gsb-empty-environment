cmake_minimum_required(VERSION 3.16)
project(calypso_secure_session VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(calypso_secure STATIC
    src/common.cpp
    src/crypto.cpp
    src/apdu.cpp
    src/ratchet.cpp
    src/replay.cpp
    src/transaction.cpp
    src/record_store.cpp
    src/diversification.cpp
    src/session.cpp
    src/card_emulator.cpp
)

target_include_directories(calypso_secure PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(calypso_secure PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wall -Wextra -Wpedantic>
)

add_executable(calypso_tests
    tests/test_main.cpp
    tests/test_crypto.cpp
    tests/test_apdu.cpp
    tests/test_diversification.cpp
    tests/test_ratchet.cpp
    tests/test_session.cpp
    tests/test_attacks.cpp
)

target_link_libraries(calypso_tests PRIVATE calypso_secure)
target_compile_options(calypso_tests PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wall -Wextra -Wpedantic>
)

option(CALYPSO_BUILD_EXAMPLES "Build Calypso examples" ON)
if(CALYPSO_BUILD_EXAMPLES)
    add_executable(calypso_basic_example examples/basic_session.cpp)
    target_link_libraries(calypso_basic_example PRIVATE calypso_secure)
    target_compile_options(calypso_basic_example PRIVATE
        $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wall -Wextra -Wpedantic>
    )
endif()

enable_testing()
add_test(NAME calypso_unit_tests COMMAND calypso_tests)

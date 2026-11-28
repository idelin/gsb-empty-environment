cmake_minimum_required(VERSION 3.16)
project(quic_gateway LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
    find_program(QUIC_GATEWAY_CLT_AR
        NAMES ar
        PATHS "/Library/Developer/CommandLineTools/usr/bin"
        NO_DEFAULT_PATH)
    find_program(QUIC_GATEWAY_CLT_RANLIB
        NAMES ranlib
        PATHS "/Library/Developer/CommandLineTools/usr/bin"
        NO_DEFAULT_PATH)
    if(QUIC_GATEWAY_CLT_AR AND QUIC_GATEWAY_CLT_RANLIB)
        set(CMAKE_AR "${QUIC_GATEWAY_CLT_AR}"
            CACHE FILEPATH "Archiver for QUIC gateway" FORCE)
        set(CMAKE_RANLIB "${QUIC_GATEWAY_CLT_RANLIB}"
            CACHE FILEPATH "Ranlib for QUIC gateway" FORCE)
    endif()
endif()

set(QUIC_GATEWAY_WARNING_FLAGS
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(quic_gateway STATIC
    src/anti_amplification.cpp
    src/common.cpp
    src/crypto.cpp
    src/quic.cpp
    src/retry_token.cpp
    src/version_negotiation.cpp)

target_include_directories(quic_gateway
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_compile_options(quic_gateway PRIVATE ${QUIC_GATEWAY_WARNING_FLAGS})

option(QUIC_GATEWAY_BUILD_TESTS "Build QUIC gateway unit tests" ON)

if(QUIC_GATEWAY_BUILD_TESTS)
    enable_testing()

    add_executable(quic_gateway_tests
        tests/test_main.cpp
        tests/test_crypto_varint.cpp
        tests/test_parser.cpp
        tests/test_security.cpp)
    target_link_libraries(quic_gateway_tests PRIVATE quic_gateway)
    target_compile_options(quic_gateway_tests
        PRIVATE
            ${QUIC_GATEWAY_WARNING_FLAGS})

    add_test(NAME quic_gateway_tests COMMAND quic_gateway_tests)
endif()

include(GNUInstallDirs)
install(TARGETS quic_gateway
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

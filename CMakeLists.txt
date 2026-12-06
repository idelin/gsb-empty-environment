cmake_minimum_required(VERSION 3.16)
project(w07_7207808338 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(RAIL50159_BUILD_TESTS "Build rail50159 unit tests" ON)
option(RAIL50159_BUILD_EXAMPLES "Build rail50159 examples" ON)

add_library(rail50159 STATIC
    src/common.cpp
    src/crc32.cpp
    src/sha256.cpp
    src/hmac_sha256.cpp
    src/frame.cpp
    src/frame_codec.cpp
    src/sequence_window.cpp
    src/time.cpp
    src/secure_channel.cpp
)

add_library(rail50159::rail50159 ALIAS rail50159)

target_include_directories(rail50159 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(rail50159 PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
    )
endif()

set_target_properties(rail50159 PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)

include(GNUInstallDirs)
install(TARGETS rail50159 ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(RAIL50159_BUILD_TESTS)
    enable_testing()

    add_executable(rail50159_tests
        tests/test_main.cpp
        tests/test_crypto.cpp
        tests/test_protocol.cpp
        tests/test_sequence.cpp
        tests/test_channel.cpp
    )

    target_link_libraries(rail50159_tests PRIVATE rail50159::rail50159)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(rail50159_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
        )
    endif()

    add_test(NAME rail50159_unit_tests COMMAND rail50159_tests)
endif()

if(RAIL50159_BUILD_EXAMPLES)
    add_executable(rail50159_basic_example examples/basic_channel.cpp)
    target_link_libraries(rail50159_basic_example PRIVATE rail50159::rail50159)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(rail50159_basic_example PRIVATE
            -Wall
            -Wextra
            -Wpedantic
        )
    endif()
endif()

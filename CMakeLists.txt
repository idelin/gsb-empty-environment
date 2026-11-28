cmake_minimum_required(VERSION 3.16)
project(dcap_quote_verifier VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(dcap_quote STATIC
    src/quote.cpp
    src/sha256.cpp
)

target_include_directories(dcap_quote
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(dcap_quote PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(dcap_quote_tests tests/quote_tests.cpp)
    target_link_libraries(dcap_quote_tests PRIVATE dcap_quote)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(dcap_quote_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()
    add_test(NAME dcap_quote_tests COMMAND dcap_quote_tests)
endif()

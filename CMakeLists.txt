cmake_minimum_required(VERSION 3.16)
project(sip_digest_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sip_digest
    src/sip_digest.cpp
)
add_library(sip_digest::sip_digest ALIAS sip_digest)
target_include_directories(sip_digest
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(sip_digest PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(sip_digest PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
elseif(MSVC)
    target_compile_options(sip_digest PRIVATE /W4 /WX)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(sip_digest_tests
        tests/sip_digest_tests.cpp
    )
    target_link_libraries(sip_digest_tests PRIVATE sip_digest)
    target_compile_features(sip_digest_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(sip_digest_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    elseif(MSVC)
        target_compile_options(sip_digest_tests PRIVATE /W4 /WX)
    endif()

    add_test(NAME sip_digest_tests COMMAND sip_digest_tests)
endif()

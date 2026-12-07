cmake_minimum_required(VERSION 3.16)
project(ospf_crypto_auth VERSION 1.0.0 LANGUAGES CXX)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
    find_program(OSPF_CRYPTO_AR
        NAMES ar
        HINTS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(OSPF_CRYPTO_AR)
        set(CMAKE_AR "${OSPF_CRYPTO_AR}" CACHE FILEPATH "Archiver" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ospf_crypto
    src/sha256.cpp
    src/hmac_sha256.cpp
    src/ospf_auth.cpp
)
target_include_directories(ospf_crypto
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(ospf_crypto PRIVATE /W4 /permissive-)
else()
    target_compile_options(ospf_crypto PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(ospf_auth_tests tests/test_ospf_auth.cpp)
target_link_libraries(ospf_auth_tests PRIVATE ospf_crypto)

enable_testing()
add_test(NAME ospf_auth_tests COMMAND ospf_auth_tests)

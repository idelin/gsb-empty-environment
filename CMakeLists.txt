cmake_minimum_required(VERSION 3.16)
if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
endif()

project(nft_audit_library CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wconversion -Werror)

add_library(nft_audit STATIC
    src/intervals.cpp
    src/model.cpp
    src/audit.cpp
    src/parser.cpp
)

target_include_directories(nft_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(nft_audit_cli tools/nft_audit_cli.cpp)
target_link_libraries(nft_audit_cli PRIVATE nft_audit)

enable_testing()

add_executable(nft_audit_tests tests/test_nft_audit.cpp)
target_link_libraries(nft_audit_tests PRIVATE nft_audit)

add_test(NAME nft_audit_tests COMMAND nft_audit_tests)

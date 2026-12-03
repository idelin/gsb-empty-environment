cmake_minimum_required(VERSION 3.16)
project(w04_b4110166f1 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar"
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
endif()

add_library(tacacsplus
    src/tacacs.cpp
)
target_include_directories(tacacsplus
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(tacacsplus PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tacacsplus PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(TACACS_BUILD_TESTS "Build the TACACS+ protocol tests" ON)
if(TACACS_BUILD_TESTS)
    enable_testing()
    add_executable(tacacs_tests tests/tacacs_tests.cpp)
    target_link_libraries(tacacs_tests PRIVATE tacacsplus)
    target_compile_features(tacacs_tests PRIVATE cxx_std_17)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(tacacs_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME tacacs_tests COMMAND tacacs_tests)
endif()

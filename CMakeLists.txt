cmake_minimum_required(VERSION 3.16)
project(w01_481785bf6c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE AND EXISTS /Library/Developer/CommandLineTools/usr/bin/ar)
    set(CMAKE_AR /Library/Developer/CommandLineTools/usr/bin/ar
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB /Library/Developer/CommandLineTools/usr/bin/ranlib
        CACHE FILEPATH "Ranlib" FORCE)
endif()

add_library(cetverify
    src/decoder.cpp
    src/elf_parser.cpp
    src/verifier.cpp
)
target_include_directories(cetverify PUBLIC include)
target_compile_options(cetverify PRIVATE
    -std=c++17 -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_subdirectory(tests)

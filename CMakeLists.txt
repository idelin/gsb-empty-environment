cmake_minimum_required(VERSION 3.16)
if(CMAKE_HOST_APPLE AND NOT CMAKE_AR AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver used by PKMv2" FORCE)
endif()
if(CMAKE_HOST_APPLE AND NOT CMAKE_RANLIB AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib used by PKMv2" FORCE)
endif()

project(w07_f73aae3587 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pkmv2 STATIC
    src/bytes.cpp
    src/aes.cpp
    src/cmac.cpp
    src/ccm.cpp
    src/window.cpp
    src/sources.cpp
    src/error.cpp
    src/messages.cpp
    src/engine.cpp
)

target_include_directories(pkmv2 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pkmv2 PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()

enable_testing()

add_executable(pkmv2_tests
    tests/test_pkmv2.cpp
)
target_link_libraries(pkmv2_tests PRIVATE pkmv2)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pkmv2_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()
add_test(NAME pkmv2_tests COMMAND pkmv2_tests)

add_executable(pkmv2_demo
    examples/demo.cpp
)
target_link_libraries(pkmv2_demo PRIVATE pkmv2)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pkmv2_demo PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()

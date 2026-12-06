cmake_minimum_required(VERSION 3.16)
project(w07_ba81357ea9 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# In minimal macOS sandboxes /usr/bin/ar can be the xcode-select shim that
# fails when no active developer directory is configured, while the real
# Command Line Tools ar sits next to the working clang. Prefer that binary
# for archiving when the default tool is the shim. No effect elsewhere.
if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    if((NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$") AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LA64_ISOL_BUILD_TESTS "Build la64_isol unit tests" ON)
option(LA64_ISOL_BUILD_DEMO "Build la64_isol quickstart demo" ON)

add_library(la64_isol STATIC
    src/engine.cpp
)
target_include_directories(la64_isol PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(la64_isol PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(LA64_ISOL_BUILD_TESTS)
    enable_testing()
    add_executable(la64_isol_tests
        tests/test_la64_isol.cpp
    )
    target_link_libraries(la64_isol_tests PRIVATE la64_isol)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(la64_isol_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
    add_test(NAME la64_isol_unit COMMAND la64_isol_tests)
endif()

if(LA64_ISOL_BUILD_DEMO)
    add_executable(la64_demo
        examples/quickstart.cpp
    )
    target_link_libraries(la64_demo PRIVATE la64_isol)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(la64_demo PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
endif()

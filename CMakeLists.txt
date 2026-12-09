cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR)
    find_program(WD_REAL_AR NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(WD_REAL_AR)
        set(CMAKE_AR "${WD_REAL_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    find_program(WD_REAL_RANLIB NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(WD_REAL_RANLIB)
        set(CMAKE_RANLIB "${WD_REAL_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(wd_weighted_disk CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(wd_core STATIC
    src/core.cpp
    src/benchmark.cpp
    src/self_test.cpp
)
target_include_directories(wd_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(wd_core PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(wd_core PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

add_executable(wd_cli src/main.cpp)
target_link_libraries(wd_cli PRIVATE wd_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(wd_cli PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

add_executable(wd_tests tests/test_main.cpp)
target_link_libraries(wd_tests PRIVATE wd_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(wd_tests PRIVATE -O2 -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME wd_self_tests COMMAND wd_tests)
add_test(NAME wd_cli_self_tests COMMAND wd_cli test)

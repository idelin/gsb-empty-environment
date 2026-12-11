cmake_minimum_required(VERSION 3.16)

# Some sandboxed macOS images expose /usr/bin/ar as an Xcode shim while the
# standalone Command Line Tools contain a working binary.  Prefer the CLT
# archiver when it is present; normal systems use the ordinary PATH lookup.
if(APPLE)
    find_program(GSB_CLANG_AR
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    find_program(GSB_CLANG_RANLIB
        NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(GSB_CLANG_AR)
        set(CMAKE_AR "${GSB_CLANG_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(GSB_CLANG_RANLIB)
        set(CMAKE_RANLIB "${GSB_CLANG_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w12_c04b60bf72 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_path
    src/path_planner.cpp
)
add_library(gsb::path ALIAS gsb_path)
target_include_directories(gsb_path PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_path PRIVATE
        -Wall -Wextra -Wpedantic
    )
    target_compile_options(gsb_path PUBLIC
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:RelWithDebInfo>:-O2>
    )
endif()

add_executable(gsb_path_cli app/main.cpp)
target_link_libraries(gsb_path_cli PRIVATE gsb_path)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_path_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_executable(gsb_tests tests/test_core.cpp)
target_link_libraries(gsb_tests PRIVATE gsb_path)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME core COMMAND gsb_tests)

add_executable(gsb_random_oracle tests/test_random_oracle.cpp)
target_link_libraries(gsb_random_oracle PRIVATE gsb_path)
target_include_directories(gsb_random_oracle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_random_oracle PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME random_oracle COMMAND gsb_random_oracle)

add_executable(gsb_bench bench/bench.cpp)
target_link_libraries(gsb_bench PRIVATE gsb_path)
target_include_directories(gsb_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(gsb_bench PRIVATE -Wall -Wextra -Wpedantic)
endif()

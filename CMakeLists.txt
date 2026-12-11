cmake_minimum_required(VERSION 3.16)

# Some minimal macOS/CLT sandboxes expose /usr/bin/ar as an xcode-select shim
# while the real tools remain under CommandLineTools/usr/bin.  Prefer the real
# archive tool when it is available; this does not add any third-party dependency.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive utility" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static archive index utility" FORCE)
endif()

project(w12_8b115b85d0 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_algebra STATIC
    src/bigint.cpp
    src/sparse_matrix.cpp
    src/triplet_matrix.cpp
    src/smith.cpp
)
target_include_directories(gsb_algebra PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gsb_algebra PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wall -Wextra -Wpedantic>
)

add_executable(gsb_smith tools/gsb_smith_cli.cpp)
target_link_libraries(gsb_smith PRIVATE gsb_algebra)

add_executable(gsb_bench tools/bench.cpp)
target_link_libraries(gsb_bench PRIVATE gsb_algebra)

enable_testing()

add_executable(test_bigint tests/test_bigint.cpp)
target_link_libraries(test_bigint PRIVATE gsb_algebra)

add_executable(test_smith tests/test_smith.cpp)
target_link_libraries(test_smith PRIVATE gsb_algebra)

add_test(NAME bigint COMMAND test_bigint)
add_test(NAME smith COMMAND test_smith)

if(BUILD_TESTING)
    set_tests_properties(bigint smith PROPERTIES TIMEOUT 120)
endif()

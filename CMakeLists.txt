cmake_minimum_required(VERSION 3.16)
project(w09_2c52b40ff4 CXX)

# Some macOS sandboxes expose /usr/bin/ar as an inactive xcode-select shim even
# when the Command Line Tools archive tools are present. Prefer the real tools.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_library(gsb_boolean STATIC src/gsb_boolean.cpp)
target_include_directories(gsb_boolean PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_boolean PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable)
endif()

add_executable(gsb_test tests/test_boolean.cpp)
target_link_libraries(gsb_test PRIVATE gsb_boolean)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_test PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable)
endif()
enable_testing()
add_test(NAME gsb_unit COMMAND gsb_test)

add_executable(gsb_capi tests/capi_smoke.cpp)
target_link_libraries(gsb_capi PRIVATE gsb_boolean)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_capi PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable)
endif()
add_test(NAME gsb_c_abi COMMAND gsb_capi)

add_executable(gsb_smoke tests/smoke.cpp)
target_link_libraries(gsb_smoke PRIVATE gsb_boolean)

add_executable(gsb_overlap_debug tests/overlap_debug.cpp)
target_link_libraries(gsb_overlap_debug PRIVATE gsb_boolean)

add_executable(gsb_bench bench/bench_boolean.cpp)
target_link_libraries(gsb_bench PRIVATE gsb_boolean)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_bench PRIVATE -O3)
    target_compile_options(gsb_boolean PRIVATE -O3)
endif()

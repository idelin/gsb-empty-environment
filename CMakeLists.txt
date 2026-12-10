cmake_minimum_required(VERSION 3.16)

# The managed macOS shell can expose /usr/bin/ar as an xcode-select shim even
# when the Command Line Tools binaries are usable directly.  Prefer the real
# archiver when that standard path exists; this is a no-op on other platforms.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static ranlib" FORCE)
endif()

project(sparse_lp_newton CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(sparse_lp_newton STATIC
    src/sparse_matrix.cpp
    src/ordering.cpp
    src/sparse_cholesky.cpp
    src/newton_solver.cpp
    src/ipm.cpp
)

target_include_directories(sparse_lp_newton PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(sparse_lp_newton PUBLIC
        -Wall -Wextra -Wpedantic
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:RelWithDebInfo>:-O2 -g>
    )
endif()

add_executable(sparse_lp_benchmark bench/benchmark.cpp)
target_link_libraries(sparse_lp_benchmark PRIVATE sparse_lp_newton)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(sparse_lp_benchmark PRIVATE
        -Wall -Wextra -Wpedantic
        $<$<CONFIG:Release>:-O3>
    )
endif()

add_executable(sparse_lp_smoke tests/smoke.cpp)
target_link_libraries(sparse_lp_smoke PRIVATE sparse_lp_newton)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(sparse_lp_smoke PRIVATE -Wall -Wextra)
endif()

enable_testing()
add_test(NAME smoke COMMAND sparse_lp_smoke)

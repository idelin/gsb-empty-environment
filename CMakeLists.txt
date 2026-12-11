cmake_minimum_required(VERSION 3.16)
project(w12_f98cc53454 CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS shells expose /usr/bin/ar as an xcode-select shim even when the
# standalone Command Line Tools provide a working ar next to clang++.  Prefer
# the archiver from the resolved compiler toolchain directory.
get_filename_component(GSB_CXX_COMPILER_REAL "${CMAKE_CXX_COMPILER}" REALPATH)
get_filename_component(GSB_TOOLCHAIN_BIN "${GSB_CXX_COMPILER_REAL}" DIRECTORY)
if(EXISTS "${GSB_TOOLCHAIN_BIN}/ar")
    set(CMAKE_AR "${GSB_TOOLCHAIN_BIN}/ar" CACHE FILEPATH "Static archiver" FORCE)
endif()
if(EXISTS "${GSB_TOOLCHAIN_BIN}/ranlib")
    set(CMAKE_RANLIB "${GSB_TOOLCHAIN_BIN}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_tridiagonal STATIC
    src/tridiagonal.cpp
)

target_include_directories(gsb_tridiagonal PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(gsb_tridiagonal PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wpedantic>
    $<$<CONFIG:Release>:-O3>
    $<$<CONFIG:RelWithDebInfo>:-O3>
)

add_executable(gsb_tests tests/test_solver.cpp)
target_link_libraries(gsb_tests PRIVATE gsb_tridiagonal)
target_compile_options(gsb_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
    $<$<CONFIG:Release>:-O3>
)

add_executable(gsb_cli src/cli.cpp)
target_link_libraries(gsb_cli PRIVATE gsb_tridiagonal)
target_compile_options(gsb_cli PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
    $<$<CONFIG:Release>:-O3>
)

add_executable(solver src/cli.cpp)
target_link_libraries(solver PRIVATE gsb_tridiagonal)
target_compile_options(solver PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
    $<$<CONFIG:Release>:-O3>
)

add_executable(gsb_benchmark src/benchmark.cpp)
target_link_libraries(gsb_benchmark PRIVATE gsb_tridiagonal)
target_compile_options(gsb_benchmark PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
    $<$<CONFIG:Release>:-O3>
)

enable_testing()
add_test(NAME gsb_correctness COMMAND gsb_tests)

include(GNUInstallDirs)
install(TARGETS gsb_tridiagonal
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(TARGETS gsb_cli
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(TARGETS solver
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)

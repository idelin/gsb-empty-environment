cmake_minimum_required(VERSION 3.16)

if(APPLE)
    find_program(VOXEL_NATIVE_AR ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(VOXEL_NATIVE_AR)
        set(CMAKE_AR "${VOXEL_NATIVE_AR}" CACHE FILEPATH "Static archiver" FORCE)
    endif()
    find_program(VOXEL_NATIVE_RANLIB ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(VOXEL_NATIVE_RANLIB)
        set(CMAKE_RANLIB "${VOXEL_NATIVE_RANLIB}" CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

project(w12_b953ab1cf5 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(VOXEL_TOPOLOGY_BUILD_TESTS "Build voxel topology tests" ON)
option(VOXEL_TOPOLOGY_BUILD_BENCHMARKS "Build voxel topology benchmarks" ON)
option(VOXEL_TOPOLOGY_BUILD_CLI "Build raw-volume command line tool" ON)
option(VOXEL_TOPOLOGY_BUILD_EXAMPLES "Build usage examples" ON)

add_library(voxel_topology STATIC
    src/voxel_topology.cpp
)

add_library(voxel_topology::voxel_topology ALIAS voxel_topology)

target_include_directories(voxel_topology
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(voxel_topology PUBLIC cxx_std_20)

target_compile_options(voxel_topology PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(voxel_topology PRIVATE
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:RelWithDebInfo>:-O3>
    )
endif()

if(VOXEL_TOPOLOGY_BUILD_TESTS)
    enable_testing()
    add_executable(test_voxel_topology tests/test_voxel_topology.cpp)
    target_link_libraries(test_voxel_topology PRIVATE voxel_topology::voxel_topology)
    target_compile_options(test_voxel_topology PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME voxel_topology_exhaustive COMMAND test_voxel_topology)
endif()

if(VOXEL_TOPOLOGY_BUILD_CLI)
    add_executable(voxel_topology_cli tools/voxel_topology_cli.cpp)
    target_link_libraries(voxel_topology_cli PRIVATE voxel_topology::voxel_topology)
    target_compile_options(voxel_topology_cli PRIVATE -Wall -Wextra -Wpedantic)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(voxel_topology_cli PRIVATE
            $<$<CONFIG:Release>:-O3>
            $<$<CONFIG:RelWithDebInfo>:-O3>
        )
    endif()
endif()

if(VOXEL_TOPOLOGY_BUILD_BENCHMARKS)
    add_executable(benchmark_voxel_topology tests/benchmark_voxel_topology.cpp)
    target_link_libraries(benchmark_voxel_topology PRIVATE voxel_topology::voxel_topology)
    target_compile_options(benchmark_voxel_topology PRIVATE -Wall -Wextra -Wpedantic)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(benchmark_voxel_topology PRIVATE
            $<$<CONFIG:Release>:-O3>
            $<$<CONFIG:RelWithDebInfo>:-O3>
        )
    endif()

    add_executable(naive_cc_benchmark tests/naive_cc_benchmark.cpp)
    target_compile_options(naive_cc_benchmark PRIVATE -Wall -Wextra -Wpedantic)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(naive_cc_benchmark PRIVATE
            $<$<CONFIG:Release>:-O3>
            $<$<CONFIG:RelWithDebInfo>:-O3>
        )
    endif()
endif()

if(VOXEL_TOPOLOGY_BUILD_EXAMPLES)
    add_executable(voxel_topology_basic_example examples/basic_usage.cpp)
    target_link_libraries(voxel_topology_basic_example
        PRIVATE voxel_topology::voxel_topology)
    target_compile_options(voxel_topology_basic_example PRIVATE
        -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS voxel_topology
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)
if(VOXEL_TOPOLOGY_BUILD_CLI)
    install(TARGETS voxel_topology_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

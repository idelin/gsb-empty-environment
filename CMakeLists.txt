cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
endif()

project(w05_386dc21d1a CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(prefetch_safety STATIC
    src/prefetch_safety.cpp
)
target_include_directories(prefetch_safety PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(prefetch_safety PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
)

add_executable(prefetch_tests
    tests/test_prefetch_safety.cpp
)
target_link_libraries(prefetch_tests PRIVATE prefetch_safety)
target_compile_options(prefetch_tests PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
)

add_executable(prefetch_audit
    tools/prefetch_audit.cpp
)
target_link_libraries(prefetch_audit PRIVATE prefetch_safety)
target_compile_options(prefetch_audit PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
)

enable_testing()
add_test(
    NAME prefetch_unit_tests
    COMMAND prefetch_tests
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
)

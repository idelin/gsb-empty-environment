cmake_minimum_required(VERSION 3.16)
project(w10b2_4930f808f7 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The sandboxed macOS toolchain wrappers in /usr/bin occasionally depend on an
# interactive xcode-select setting.  Prefer the concrete CommandLineTools
# binaries when they are available.
if(APPLE)
    foreach(tool ar ranlib nm ld)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/${tool}")
            string(TOUPPER "${tool}" tool_upper)
            set(CMAKE_${tool_upper}
                "/Library/Developer/CommandLineTools/usr/bin/${tool}"
                CACHE FILEPATH "" FORCE)
        endif()
    endforeach()
endif()

option(COHESION_BUILD_TESTS "Build cohesion correctness tests" ON)
option(COHESION_BUILD_BENCH "Build the cohesion benchmark utility" ON)

add_library(cohesion STATIC
    src/cohesion.cpp
)
target_include_directories(cohesion PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(cohesion PUBLIC cxx_std_17)

add_executable(cohesion_cli src/main.cpp)
target_link_libraries(cohesion_cli PRIVATE cohesion)

if(COHESION_BUILD_BENCH)
    add_executable(cohesion_bench bench/cohesion_bench.cpp)
    target_link_libraries(cohesion_bench PRIVATE cohesion)
endif()

if(COHESION_BUILD_TESTS)
    enable_testing()
    add_executable(cohesion_tests tests/cohesion_tests.cpp)
    target_link_libraries(cohesion_tests PRIVATE cohesion)
    add_test(NAME cohesion_tests COMMAND cohesion_tests)
endif()

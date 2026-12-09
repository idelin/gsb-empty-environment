cmake_minimum_required(VERSION 3.16)
project(banded_solver CXX)

if(APPLE)
    # In restricted CI images /usr/bin/ar is an xcrun wrapper that fails
    # without a full Xcode installation.  Prefer the real binutils sibling
    # of the selected compiler when it exists.
    get_filename_component(_banded_cc_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    foreach(_banded_bin
            "${_banded_cc_dir}"
            "/Library/Developer/CommandLineTools/usr/bin"
            "/opt/homebrew/bin")
        if(EXISTS "${_banded_bin}/ar")
            set(CMAKE_AR "${_banded_bin}/ar" CACHE FILEPATH "" FORCE)
        endif()
        if(EXISTS "${_banded_bin}/ranlib")
            set(CMAKE_RANLIB "${_banded_bin}/ranlib" CACHE FILEPATH "" FORCE)
        endif()
    endforeach()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(banded STATIC src/banded_solver.cpp)
target_include_directories(banded
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(banded PUBLIC cxx_std_17)

if(APPLE)
    # Accelerate supplies the BLAS-3 kernels that make the panel factor and
    # blocked triangular solves fast.  The core solver remains single-threaded.
    target_compile_definitions(banded PUBLIC BANDED_USE_ACCELERATE)
    target_link_libraries(banded PUBLIC "-framework Accelerate")
    target_compile_options(banded PRIVATE -Wno-deprecated-declarations)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(banded_tests tests/test_banded.cpp)
    target_link_libraries(banded_tests PRIVATE banded)
    add_test(NAME banded_tests COMMAND banded_tests)
endif()

option(BANDED_BUILD_BENCH "Build the large benchmark driver" ON)
if(BANDED_BUILD_BENCH)
    add_executable(banded_bench bench/benchmark.cpp)
    target_link_libraries(banded_bench PRIVATE banded)
endif()

install(TARGETS banded
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)

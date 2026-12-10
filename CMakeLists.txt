cmake_minimum_required(VERSION 3.16)
project(sparse_direct LANGUAGES CXX)

if(APPLE)
    execute_process(
        COMMAND ${CMAKE_AR} --version
        RESULT_VARIABLE SPARSE_DIRECT_AR_RESULT
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT SPARSE_DIRECT_AR_RESULT EQUAL 0)
        set(SPARSE_DIRECT_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
        if(EXISTS "${SPARSE_DIRECT_CLT_BIN}/ar")
            set(CMAKE_AR "${SPARSE_DIRECT_CLT_BIN}/ar"
                CACHE FILEPATH "" FORCE)
        endif()
        if(EXISTS "${SPARSE_DIRECT_CLT_BIN}/ranlib")
            set(CMAKE_RANLIB "${SPARSE_DIRECT_CLT_BIN}/ranlib"
                CACHE FILEPATH "" FORCE)
        endif()
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(SPARSE_DIRECT_BUILD_TESTS "Build sparse direct solver tests" ON)
option(SPARSE_DIRECT_BUILD_BENCHMARKS "Build sparse direct solver benchmarks" ON)

add_library(sparse_direct STATIC
    src/sparse_direct.cpp
)
add_library(sparse_direct::sparse_direct ALIAS sparse_direct)

target_compile_features(sparse_direct PUBLIC cxx_std_20)
target_include_directories(sparse_direct
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(sparse_direct PRIVATE /O2 /W4)
else()
    target_compile_options(sparse_direct PRIVATE
        -O3
        -ffp-contract=fast
        -fno-math-errno
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

include(GNUInstallDirs)
install(TARGETS sparse_direct
    EXPORT sparse_directTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT sparse_directTargets
    NAMESPACE sparse_direct::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sparse_direct
)

if(SPARSE_DIRECT_BUILD_TESTS)
    enable_testing()
    add_executable(sparse_direct_tests tests/test_sparse_direct.cpp)
    target_link_libraries(sparse_direct_tests PRIVATE sparse_direct)
    add_test(NAME sparse_direct_tests COMMAND sparse_direct_tests)
endif()

if(SPARSE_DIRECT_BUILD_BENCHMARKS)
    add_executable(sparse_direct_bench bench/sparse_direct_bench.cpp)
    target_link_libraries(sparse_direct_bench PRIVATE sparse_direct)
endif()

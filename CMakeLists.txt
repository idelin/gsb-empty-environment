cmake_minimum_required(VERSION 3.20)
project(GsbExactTetrahedralization VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSB_TETRA_BUILD_TESTS "Build the self-contained test executable" ON)
option(GSB_TETRA_BUILD_BENCH "Build the micro benchmark executable" ON)

add_library(gsb_tetra STATIC
    src/TetrahedralMesher.cpp
)

target_include_directories(gsb_tetra
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(gsb_tetra PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(gsb_tetra PRIVATE /W4 /permissive-)
else()
    target_compile_options(gsb_tetra PRIVATE
        -Wall -Wextra -Wconversion -Wsign-conversion -Wshadow
        -Wpedantic -Werror=return-type
    )
endif()

include(GNUInstallDirs)
install(TARGETS gsb_tetra EXPORT GsbTetraTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT GsbTetraTargets
    FILE GsbTetraTargets.cmake
    NAMESPACE GsbTetra::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/GsbTetra
)

if(GSB_TETRA_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_tetra_tests tests/tetra_tests.cpp)
    target_link_libraries(gsb_tetra_tests PRIVATE gsb_tetra)
    add_test(NAME gsb_tetra_tests COMMAND gsb_tetra_tests)
endif()

if(GSB_TETRA_BUILD_BENCH)
    add_executable(gsb_tetra_bench bench/tetra_bench.cpp)
    target_link_libraries(gsb_tetra_bench PRIVATE gsb_tetra)
endif()

cmake_minimum_required(VERSION 3.16)

# Some macOS sandbox/CI images expose /usr/bin/ar as an xcode-select shim while
# the standalone Command Line Tools contain a working ar/ranlib. Prefer it when
# present so a plain configure/build works without extra environment setup.
if(APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static archive tool" FORCE)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Static archive index tool" FORCE)
        endif()
    endif()
endif()

project(mxf_klv VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(mxf_klv STATIC
    src/mxf_klv.cpp
)
add_library(mxf_klv::mxf_klv ALIAS mxf_klv)

target_include_directories(mxf_klv PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

set_target_properties(mxf_klv PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(MXF_KLV_CMAKE_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/mxf_klv")

install(TARGETS mxf_klv
    EXPORT mxf_klvTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/mxf_klv
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mxf_klvConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/mxf_klvConfig.cmake"
    INSTALL_DESTINATION "${MXF_KLV_CMAKE_DIR}"
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/mxf_klvConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)
install(EXPORT mxf_klvTargets
    NAMESPACE mxf_klv::
    DESTINATION "${MXF_KLV_CMAKE_DIR}"
    FILE mxf_klvTargets.cmake
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/mxf_klvConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/mxf_klvConfigVersion.cmake"
    DESTINATION "${MXF_KLV_CMAKE_DIR}"
)

set(MXF_KLV_TOP_LEVEL OFF)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(MXF_KLV_TOP_LEVEL ON)
endif()

option(MXF_KLV_BUILD_TESTS "Build mxf_klv unit tests" ${MXF_KLV_TOP_LEVEL})
option(MXF_KLV_BUILD_TOOLS "Build mxf_klv command-line inspector" ${MXF_KLV_TOP_LEVEL})
option(MXF_KLV_BUILD_BENCH "Build mxf_klv throughput benchmark" ${MXF_KLV_TOP_LEVEL})
option(MXF_KLV_BUILD_EXAMPLES "Build mxf_klv streaming example" ${MXF_KLV_TOP_LEVEL})

if(MXF_KLV_BUILD_TESTS)
    enable_testing()
    add_executable(mxf_klv_tests tests/test_mxf_klv.cpp)
    target_link_libraries(mxf_klv_tests PRIVATE mxf_klv::mxf_klv)
    add_test(NAME mxf_klv_unit COMMAND mxf_klv_tests)

    add_executable(mxf_klv_chunk_fuzz tests/fuzz_chunk_equivalence.cpp)
    target_link_libraries(mxf_klv_chunk_fuzz PRIVATE mxf_klv::mxf_klv)
    add_test(NAME mxf_klv_chunk_fuzz COMMAND mxf_klv_chunk_fuzz)
    set_tests_properties(mxf_klv_chunk_fuzz PROPERTIES TIMEOUT 180)
endif()
if(MXF_KLV_BUILD_TOOLS)
    add_executable(mxf_klv_inspect tools/mxf_klv_inspect.cpp)
    target_link_libraries(mxf_klv_inspect PRIVATE mxf_klv::mxf_klv)
endif()

if(MXF_KLV_BUILD_BENCH)
    add_executable(mxf_klv_bench bench/mxf_klv_bench.cpp)
    target_link_libraries(mxf_klv_bench PRIVATE mxf_klv::mxf_klv)
endif()

if(MXF_KLV_BUILD_EXAMPLES)
    add_executable(mxf_klv_example examples/stream_decode.cpp)
    target_link_libraries(mxf_klv_example PRIVATE mxf_klv::mxf_klv)
endif()

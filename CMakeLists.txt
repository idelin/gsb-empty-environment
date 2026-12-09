cmake_minimum_required(VERSION 3.16)
project(w10b4_d56be4fa95 CXX)
if(APPLE)
    set(_gsb_clt_tools "/Library/Developer/CommandLineTools/usr/bin")
    foreach(_gsb_tool ar ranlib ld)
        if(EXISTS "${_gsb_clt_tools}/${_gsb_tool}")
            string(TOUPPER "${_gsb_tool}" _gsb_tool_upper)
            set(CMAKE_${_gsb_tool_upper} "${_gsb_clt_tools}/${_gsb_tool}"
                CACHE FILEPATH "" FORCE)
        endif()
    endforeach()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(wavelet STATIC src/wavelet.cpp)
add_library(gsb::wavelet ALIAS wavelet)
target_include_directories(wavelet PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(wavelet PUBLIC cxx_std_17)
if(APPLE)
    target_link_libraries(wavelet PUBLIC "-framework Accelerate")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(wavelet PRIVATE
        -O3
        -ffast-math
        -ffp-contract=fast)
endif()

option(GSB_WAVELET_BUILD_TESTS "Build wavelet correctness tests" ON)
if(GSB_WAVELET_BUILD_TESTS)
    enable_testing()
    add_executable(wavelet_tests tests/test_wavelet.cpp)
    target_link_libraries(wavelet_tests PRIVATE wavelet)
    add_test(NAME wavelet_tests COMMAND wavelet_tests)
endif()

option(GSB_WAVELET_BUILD_BENCHMARK "Build the wavelet benchmark executable" ON)
if(GSB_WAVELET_BUILD_BENCHMARK)
    add_executable(wavelet_benchmark tools/wavelet_benchmark.cpp)
    target_link_libraries(wavelet_benchmark PRIVATE wavelet)
endif()

include(GNUInstallDirs)
install(TARGETS wavelet EXPORT gsb_wavelet_targets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT gsb_wavelet_targets
        NAMESPACE gsb::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gsb-wavelet)

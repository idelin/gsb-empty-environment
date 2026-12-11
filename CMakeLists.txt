cmake_minimum_required(VERSION 3.16)

project(watertight_raycast VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS command-line-tool installations expose /usr/bin/ar and
# /usr/bin/ld as xcrun shims that fail outside an interactive developer
# session. Prefer the native tools next to the selected compiler.
if(APPLE)
    get_filename_component(_wtr_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_wtr_cxx_dir "${_wtr_cxx_real}" DIRECTORY)
    foreach(_wtr_tool ar ranlib ld)
        if(EXISTS "${_wtr_cxx_dir}/${_wtr_tool}")
            if(_wtr_tool STREQUAL "ar")
                set(CMAKE_AR "${_wtr_cxx_dir}/${_wtr_tool}"
                    CACHE FILEPATH "Archiver" FORCE)
            elseif(_wtr_tool STREQUAL "ranlib")
                set(CMAKE_RANLIB "${_wtr_cxx_dir}/${_wtr_tool}"
                    CACHE FILEPATH "Archiver indexer" FORCE)
            else()
                set(CMAKE_LINKER "${_wtr_cxx_dir}/${_wtr_tool}"
                    CACHE FILEPATH "Linker" FORCE)
            endif()
        endif()
    endforeach()
    unset(_wtr_cxx_real)
    unset(_wtr_cxx_dir)
    unset(_wtr_tool)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(WTR_BUILD_TESTS "Build correctness tests" ON)
option(WTR_BUILD_BENCHMARK "Build the benchmark executable" ON)

add_library(wtr STATIC
    src/raycast.cpp
)
add_library(wtr::wtr ALIAS wtr)

target_include_directories(wtr
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(wtr PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(wtr PRIVATE
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-DNDEBUG>
        -Wall
        -Wextra
        -Wpedantic
    )
elseif(MSVC)
    target_compile_options(wtr PRIVATE /O2 /W4)
endif()

include(GNUInstallDirs)
install(TARGETS wtr
    EXPORT wtrTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT wtrTargets
    FILE wtrTargets.cmake
    NAMESPACE wtr::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/wtr
)

if(WTR_BUILD_TESTS)
    enable_testing()
    add_executable(wtr_tests tests/test_raycast.cpp)
    target_link_libraries(wtr_tests PRIVATE wtr::wtr)
    add_test(NAME wtr_tests COMMAND wtr_tests)
endif()

if(WTR_BUILD_BENCHMARK)
    add_executable(wtr_bench benchmark/benchmark.cpp)
    target_link_libraries(wtr_bench PRIVATE wtr::wtr)
endif()

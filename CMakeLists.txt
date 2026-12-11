cmake_minimum_required(VERSION 3.16)

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(_mtfin_clt_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_mtfin_clt_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_mtfin_clt_ar}" AND EXISTS "${_mtfin_clt_ranlib}")
        execute_process(
            COMMAND /usr/bin/ar --version
            RESULT_VARIABLE _mtfin_system_ar_result
            OUTPUT_QUIET
            ERROR_QUIET
        )
        if(NOT _mtfin_system_ar_result EQUAL 0)
            if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar")
                set(CMAKE_AR "${_mtfin_clt_ar}" CACHE FILEPATH "ar tool" FORCE)
            endif()
            if(NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
                set(CMAKE_RANLIB "${_mtfin_clt_ranlib}" CACHE FILEPATH "ranlib tool" FORCE)
            endif()
        endif()
    endif()
endif()

project(mtfin_audit_gateway VERSION 1.0.0 LANGUAGES CXX)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(_mtfin_default_tools ON)
else()
    set(_mtfin_default_tools OFF)
endif()

option(MTFIN_BUILD_TESTS "Build the dependency-free test suite" ${_mtfin_default_tools})
option(MTFIN_BUILD_EXAMPLES "Build command-line examples" ${_mtfin_default_tools})
option(MTFIN_BUILD_BENCHMARKS "Build the throughput benchmark" ${_mtfin_default_tools})

add_library(mtfin src/parser.cpp)
add_library(mtfin::mtfin ALIAS mtfin)

target_compile_features(mtfin PUBLIC cxx_std_20)
target_include_directories(mtfin
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_options(mtfin PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall -Wextra -Wpedantic>
)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS mtfin EXPORT mtfinTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT mtfinTargets
    FILE mtfinTargets.cmake
    NAMESPACE mtfin::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mtfin
)
configure_package_config_file(
    cmake/mtfinConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/mtfinConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mtfin
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/mtfinConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/mtfinConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/mtfinConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mtfin
)

if(MTFIN_BUILD_EXAMPLES)
    add_executable(mtfin_dump examples/mtfin_dump.cpp)
    target_link_libraries(mtfin_dump PRIVATE mtfin::mtfin)
endif()

if(MTFIN_BUILD_TESTS)
    enable_testing()
    add_executable(mtfin_tests tests/test_parser.cpp)
    target_link_libraries(mtfin_tests PRIVATE mtfin::mtfin)
    add_test(NAME mtfin_tests COMMAND mtfin_tests)
endif()

if(MTFIN_BUILD_BENCHMARKS)
    add_executable(mtfin_bench benchmarks/bench_parser.cpp)
    target_link_libraries(mtfin_bench PRIVATE mtfin::mtfin)
    target_compile_options(mtfin_bench PRIVATE
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-O3>
    )
endif()

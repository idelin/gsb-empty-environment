cmake_minimum_required(VERSION 3.16)

project(mschapv2 LANGUAGES CXX VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# A command-line-tools shim can make /usr/bin/ar unusable when no developer
# directory is selected. Fall back to the archiver beside the real compiler.
if(APPLE)
    execute_process(
        COMMAND "${CMAKE_AR}" --version
        RESULT_VARIABLE _mschapv2_ar_result
        OUTPUT_QUIET
        ERROR_QUIET)
    if(NOT _mschapv2_ar_result EQUAL 0)
        get_filename_component(
            _mschapv2_compiler "${CMAKE_CXX_COMPILER}" REALPATH)
        get_filename_component(
            _mschapv2_compiler_dir "${_mschapv2_compiler}" DIRECTORY)
        if(EXISTS "${_mschapv2_compiler_dir}/ar")
            set(
                CMAKE_AR
                "${_mschapv2_compiler_dir}/ar"
                CACHE FILEPATH "Archiver" FORCE)
        endif()
        if(EXISTS "${_mschapv2_compiler_dir}/ranlib")
            set(
                CMAKE_RANLIB
                "${_mschapv2_compiler_dir}/ranlib"
                CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

find_package(Threads REQUIRED)

add_library(mschapv2 src/mschapv2.cpp)
add_library(mschapv2::mschapv2 ALIAS mschapv2)

target_include_directories(
    mschapv2
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_link_libraries(mschapv2 PUBLIC Threads::Threads)
target_compile_features(mschapv2 PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(mschapv2 PRIVATE /W4 /permissive-)
else()
    target_compile_options(mschapv2 PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(
        mschapv2_tests
        tests/test_mschapv2.cpp
        tests/reference_crypto.cpp)
    target_link_libraries(mschapv2_tests PRIVATE mschapv2::mschapv2)
    if(MSVC)
        target_compile_options(mschapv2_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(
            mschapv2_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME mschapv2_tests COMMAND mschapv2_tests)
endif()

include(GNUInstallDirs)
install(TARGETS mschapv2 EXPORT mschapv2Targets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT mschapv2Targets
    NAMESPACE mschapv2::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mschapv2)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    cmake/mschapv2Config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/mschapv2Config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mschapv2)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/mschapv2ConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(
    FILES
        ${CMAKE_CURRENT_BINARY_DIR}/mschapv2Config.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/mschapv2ConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mschapv2)

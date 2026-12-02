cmake_minimum_required(VERSION 3.16)

project(tsn_psfp
    VERSION 1.0.0
    DESCRIPTION "Dependency-free IEEE 802.1Qci PSFP policy engine"
    LANGUAGES CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(tsn_psfp STATIC
    src/psfp.cpp)
add_library(tsn::psfp ALIAS tsn_psfp)

target_include_directories(tsn_psfp
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

target_compile_features(tsn_psfp PUBLIC cxx_std_17)
set_target_properties(tsn_psfp PROPERTIES
    CXX_EXTENSIONS OFF
    EXPORT_NAME psfp
    POSITION_INDEPENDENT_CODE ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tsn_psfp PRIVATE
        -Wall
        -Wextra
        -Wpedantic)
elseif(MSVC)
    target_compile_options(tsn_psfp PRIVATE /W4)
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(tsn_psfp_tests
        tests/test_psfp.cpp)
    target_link_libraries(tsn_psfp_tests PRIVATE tsn_psfp)
    target_compile_features(tsn_psfp_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(tsn_psfp_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic)
    elseif(MSVC)
        target_compile_options(tsn_psfp_tests PRIVATE /W4)
    endif()

    add_test(NAME tsn_psfp_tests COMMAND tsn_psfp_tests)
endif()

install(TARGETS tsn_psfp
    EXPORT tsn_psfp_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT tsn_psfp_targets
    NAMESPACE tsn::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/tsn_psfp)

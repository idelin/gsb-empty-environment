cmake_minimum_required(VERSION 3.20)

project(gsb_edit_search
    VERSION 1.0.0
    DESCRIPTION "Exact bounded Levenshtein pair search"
    LANGUAGES CXX)

if(APPLE)
    # Some managed macOS toolchains expose a failing /usr/bin/ar shim.
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB
            "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Archiver indexer" FORCE)
    endif()
endif()

option(GSB_BUILD_TESTS "Build correctness tests" ON)
option(GSB_BUILD_BENCHMARK "Build the benchmark driver" ON)

add_library(gsb_edit_search STATIC src/edit_search.cpp)
add_library(gsb::edit_search ALIAS gsb_edit_search)
add_library(edit_search ALIAS gsb_edit_search)
set_target_properties(gsb_edit_search PROPERTIES EXPORT_NAME edit_search)

target_include_directories(gsb_edit_search
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(gsb_edit_search PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(gsb_edit_search PRIVATE
        $<$<CONFIG:Release>:/O2>)
else()
    target_compile_options(gsb_edit_search PRIVATE
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-DNDEBUG>)
endif()

add_executable(gsb_edit_search_cli app/main.cpp)
set_target_properties(gsb_edit_search_cli PROPERTIES
    OUTPUT_NAME gsb_edit_search)
target_link_libraries(gsb_edit_search_cli PRIVATE gsb_edit_search)

if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_edit_search_tests tests/test_edit_search.cpp)
    target_link_libraries(gsb_edit_search_tests PRIVATE gsb_edit_search)
    add_test(NAME gsb_edit_search_tests
             COMMAND gsb_edit_search_tests)
endif()

if(GSB_BUILD_BENCHMARK)
    add_executable(gsb_edit_search_benchmark tests/benchmark.cpp)
    target_link_libraries(gsb_edit_search_benchmark
        PRIVATE gsb_edit_search)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS gsb_edit_search
    EXPORT gsb_edit_searchTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS gsb_edit_search_cli
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT gsb_edit_searchTargets
    FILE gsb_edit_searchTargets.cmake
    NAMESPACE gsb::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gsb_edit_search)

configure_package_config_file(
    cmake/gsb_edit_searchConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/gsb_edit_searchConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gsb_edit_search)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/gsb_edit_searchConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/gsb_edit_searchConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/gsb_edit_searchConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gsb_edit_search)

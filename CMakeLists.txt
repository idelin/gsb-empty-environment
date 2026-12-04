cmake_minimum_required(VERSION 3.16)

project(hfs_guard VERSION 1.0.0 LANGUAGES CXX)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    execute_process(
        COMMAND "${CMAKE_AR}" --version
        RESULT_VARIABLE _hfs_guard_ar_probe
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT _hfs_guard_ar_probe EQUAL 0)
        set(CMAKE_AR
            "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "HFS+ Guard static-library archiver" FORCE)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB
                "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "HFS+ Guard static-library indexer" FORCE)
        endif()
    endif()
endif()

add_library(hfs_guard STATIC
    src/hfs_guard.cpp
)
add_library(hfs_guard::hfs_guard ALIAS hfs_guard)

target_compile_features(hfs_guard PUBLIC cxx_std_17)
target_include_directories(hfs_guard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
set_target_properties(hfs_guard PROPERTIES
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

include(CTest)
if(BUILD_TESTING)
    add_executable(hfs_guard_tests
        tests/hfs_guard_tests.cpp
        tests/hfs_test_image.cpp
    )
    target_link_libraries(hfs_guard_tests PRIVATE hfs_guard::hfs_guard)
    target_include_directories(hfs_guard_tests PRIVATE tests)
    add_test(NAME hfs_guard_unit_tests COMMAND hfs_guard_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

configure_package_config_file(
    cmake/hfs_guardConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/hfs_guardConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/hfs_guard
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/hfs_guardConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(TARGETS hfs_guard
    EXPORT hfs_guardTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT hfs_guardTargets
    FILE hfs_guardTargets.cmake
    NAMESPACE hfs_guard::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/hfs_guard
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/hfs_guardConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/hfs_guardConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/hfs_guard
)

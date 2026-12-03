cmake_minimum_required(VERSION 3.16)

project(emv_oda VERSION 1.0.0 LANGUAGES CXX)

option(EMV_ODA_BUILD_TESTS "Build the EMV ODA test suite" ON)

# Some command-line-tools-only macOS hosts have a /usr/bin/ar shim that fails
# when xcode-select is not configured. Prefer the real toolchain archiver when
# it is available at its documented location.
if(APPLE)
    find_program(EMV_ODA_ARCHIVER
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    find_program(EMV_ODA_RANLIB
        NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(EMV_ODA_ARCHIVER)
        set(CMAKE_AR "${EMV_ODA_ARCHIVER}" CACHE FILEPATH "" FORCE)
    endif()
    if(EMV_ODA_RANLIB)
        set(CMAKE_RANLIB "${EMV_ODA_RANLIB}" CACHE FILEPATH "" FORCE)
    endif()
endif()

add_library(emv_oda
    src/types.cpp
    src/ber_tlv.cpp
    src/certificates.cpp
    src/oda.cpp
    src/unpredictable_number.cpp
)
add_library(emv::oda ALIAS emv_oda)

target_include_directories(emv_oda
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(emv_oda PUBLIC cxx_std_17)
set_target_properties(emv_oda PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    EXPORT_NAME oda
)

if(MSVC)
    target_compile_options(emv_oda PRIVATE /W4 /permissive-)
else()
    target_compile_options(emv_oda PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS emv_oda
    EXPORT emv_odaTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT emv_odaTargets
    FILE emv_odaTargets.cmake
    NAMESPACE emv::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/emv_oda
)

include(CMakePackageConfigHelpers)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/emv_odaConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/emv_odaConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/emv_odaConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/emv_oda
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/emv_odaConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/emv_odaConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/emv_oda
)

if(EMV_ODA_BUILD_TESTS)
    enable_testing()
    add_executable(emv_oda_tests tests/emv_oda_tests.cpp)
    target_link_libraries(emv_oda_tests PRIVATE emv_oda)
    target_compile_features(emv_oda_tests PRIVATE cxx_std_17)
    set_target_properties(emv_oda_tests PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    if(MSVC)
        target_compile_options(emv_oda_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(emv_oda_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME emv_oda_tests COMMAND emv_oda_tests)
endif()

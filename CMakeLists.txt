cmake_minimum_required(VERSION 3.16)

project(pci_acs_isolation_verifier VERSION 1.0.0 LANGUAGES CXX)

option(PCI_ACS_BUILD_TESTS "Build the self-contained unit tests" ON)

add_library(pci_acs
    src/pci_acs.cpp
)
add_library(pci_acs::pci_acs ALIAS pci_acs)

target_compile_features(pci_acs PUBLIC cxx_std_17)
set_target_properties(pci_acs PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(pci_acs
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(pci_acs PRIVATE /W4 /permissive- /WX)
else()
    target_compile_options(pci_acs PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

if(PCI_ACS_BUILD_TESTS)
    enable_testing()

    add_executable(pci_acs_tests
        tests/test_pci_acs.cpp
    )
    target_link_libraries(pci_acs_tests PRIVATE pci_acs::pci_acs)
    set_target_properties(pci_acs_tests PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    if(MSVC)
        target_compile_options(pci_acs_tests PRIVATE /W4 /permissive- /WX)
    else()
        target_compile_options(pci_acs_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME pci_acs_tests COMMAND pci_acs_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

configure_package_config_file(
    cmake/pci_acsConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/pci_acsConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/pci_acs"
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/pci_acsConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(TARGETS pci_acs
    EXPORT pci_acsTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT pci_acsTargets
    FILE pci_acsTargets.cmake
    NAMESPACE pci_acs::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/pci_acs
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/pci_acsConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/pci_acsConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/pci_acs"
)

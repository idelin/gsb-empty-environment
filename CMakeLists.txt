cmake_minimum_required(VERSION 3.16)
project(nvme_prp_sgl VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

add_library(nvme_prp_sgl src/prp_sgl.cpp)
add_library(nvme::prp_sgl ALIAS nvme_prp_sgl)
set_target_properties(nvme_prp_sgl PROPERTIES EXPORT_NAME prp_sgl)

target_include_directories(
    nvme_prp_sgl
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

if(MSVC)
    target_compile_options(nvme_prp_sgl PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(
        nvme_prp_sgl PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(nvme_prp_sgl_tests tests/test_prp_sgl.cpp)
    target_link_libraries(nvme_prp_sgl_tests PRIVATE nvme::prp_sgl)
    if(MSVC)
        target_compile_options(nvme_prp_sgl_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(
            nvme_prp_sgl_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
    endif()
    add_test(NAME nvme_prp_sgl_tests COMMAND nvme_prp_sgl_tests)
endif()

install(TARGETS nvme_prp_sgl
        EXPORT nvme_prp_sgl_targets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT nvme_prp_sgl_targets
        NAMESPACE nvme::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nvme_prp_sgl)

configure_package_config_file(
    cmake/nvme_prp_sglConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/nvme_prp_sglConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nvme_prp_sgl)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/nvme_prp_sglConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/nvme_prp_sglConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/nvme_prp_sglConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nvme_prp_sgl)

cmake_minimum_required(VERSION 3.16)
project(nvme_cmb_pmr LANGUAGES CXX)

add_library(nvme_cmb_pmr INTERFACE)
add_library(nvme_cmb_pmr::nvme_cmb_pmr ALIAS nvme_cmb_pmr)
target_include_directories(
    nvme_cmb_pmr
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(nvme_cmb_pmr INTERFACE cxx_std_17)

option(NVME_CMB_PMR_BUILD_TESTS "Build the zero-dependency unit tests" ON)
option(NVME_CMB_PMR_STRICT "Enable the required warning set" ON)

if(NVME_CMB_PMR_BUILD_TESTS)
    enable_testing()
    add_executable(nvme_cmb_pmr_tests tests/test_nvme_cmb_pmr.cpp)
    target_link_libraries(nvme_cmb_pmr_tests PRIVATE nvme_cmb_pmr)
    set_target_properties(
        nvme_cmb_pmr_tests
        PROPERTIES
            CXX_STANDARD 17
            CXX_STANDARD_REQUIRED YES
            CXX_EXTENSIONS NO)
    if(NVME_CMB_PMR_STRICT)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(
                nvme_cmb_pmr_tests
                PRIVATE -Wall -Wextra -Wconversion -Werror)
        elseif(MSVC)
            target_compile_options(nvme_cmb_pmr_tests PRIVATE /W4 /WX)
        endif()
    endif()
    add_test(NAME nvme_cmb_pmr_tests COMMAND nvme_cmb_pmr_tests)
endif()

include(GNUInstallDirs)
install(TARGETS nvme_cmb_pmr EXPORT nvme_cmb_pmrTargets)
install(FILES include/nvme_cmb_pmr.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT nvme_cmb_pmrTargets
    NAMESPACE nvme_cmb_pmr::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nvme_cmb_pmr)

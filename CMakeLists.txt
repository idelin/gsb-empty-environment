cmake_minimum_required(VERSION 3.16)
project(sgx_epcm_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(SGX_AUDIT_WARNING_FLAGS /W4 /WX)
else()
    set(SGX_AUDIT_WARNING_FLAGS -Wall -Wextra -Wconversion -Werror)
endif()

add_library(sgx_epcm_audit STATIC src/epcm_audit.cpp)
target_include_directories(
    sgx_epcm_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(sgx_epcm_audit PUBLIC cxx_std_17)
target_compile_options(sgx_epcm_audit PRIVATE ${SGX_AUDIT_WARNING_FLAGS})

option(SGX_AUDIT_BUILD_TESTS "Build the SGX EPCM audit unit tests" ON)
if(SGX_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(sgx_epcm_audit_tests tests/audit_tests.cpp)
    target_link_libraries(sgx_epcm_audit_tests PRIVATE sgx_epcm_audit)
    target_compile_options(sgx_epcm_audit_tests PRIVATE
                           ${SGX_AUDIT_WARNING_FLAGS})

    add_test(NAME sgx_epcm_audit_tests COMMAND sgx_epcm_audit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS sgx_epcm_audit
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

cmake_minimum_required(VERSION 3.16)

project(perf_data_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PERF_DATA_AUDIT_BUILD_TESTS "Build the perf.data audit unit tests" ON)

add_library(perf_data_audit STATIC
    src/perf_data_audit.cpp
)
add_library(perf_audit::perf_data_audit ALIAS perf_data_audit)
set_target_properties(perf_data_audit PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(perf_data_audit PUBLIC cxx_std_17)

target_include_directories(perf_data_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(perf_data_audit PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(GNUInstallDirs)
install(TARGETS perf_data_audit
    EXPORT perf_data_audit_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(FILES include/perf_data_audit.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT perf_data_audit_targets
    NAMESPACE perf_audit::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/perf_data_audit
)

if(PERF_DATA_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(perf_data_audit_tests
        tests/test_perf_data_audit.cpp
    )
    target_link_libraries(perf_data_audit_tests PRIVATE perf_data_audit)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(perf_data_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME perf_data_audit_tests COMMAND perf_data_audit_tests)
endif()

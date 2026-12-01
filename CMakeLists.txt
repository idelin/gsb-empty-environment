cmake_minimum_required(VERSION 3.16)
project(tensor_memory_planner
    VERSION 1.0.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TMPM_BUILD_TESTS "Build tensor memory planner tests" ON)
option(TMPM_BUILD_EXAMPLES "Build tensor memory planner examples" ON)

include(GNUInstallDirs)

add_library(tensor_memory_planner STATIC
    src/tensor_memory_planner.cpp
)
add_library(tmpm::tensor_memory_planner ALIAS tensor_memory_planner)

target_include_directories(tensor_memory_planner
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_features(tensor_memory_planner PUBLIC cxx_std_17)
target_compile_options(tensor_memory_planner
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

install(TARGETS tensor_memory_planner
    EXPORT tensor_memory_plannerTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)

include(CMakePackageConfigHelpers)

install(EXPORT tensor_memory_plannerTargets
    FILE tensor_memory_plannerTargets.cmake
    NAMESPACE tmpm::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/tensor_memory_planner
)

configure_package_config_file(
    cmake/tensor_memory_plannerConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/tensor_memory_plannerConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/tensor_memory_planner"
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/tensor_memory_plannerConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/tensor_memory_plannerConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/tensor_memory_plannerConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/tensor_memory_planner"
)

if(TMPM_BUILD_TESTS)
    enable_testing()
    add_executable(tensor_memory_planner_tests
        tests/test_planner.cpp
    )
    target_link_libraries(tensor_memory_planner_tests
        PRIVATE tensor_memory_planner
    )
    target_compile_options(tensor_memory_planner_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
            # Concise aggregate test fixtures intentionally omit later fields;
            # default member initializers still value-initialize them.
            -Wno-missing-field-initializers
    )
    add_test(
        NAME tensor_memory_planner_tests
        COMMAND tensor_memory_planner_tests
    )
endif()

if(TMPM_BUILD_EXAMPLES)
    add_executable(tmpm_basic_plan examples/basic_plan.cpp)
    target_link_libraries(tmpm_basic_plan
        PRIVATE tensor_memory_planner
    )
    target_compile_options(tmpm_basic_plan
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    if(TMPM_BUILD_TESTS)
        add_test(NAME tmpm_basic_plan COMMAND tmpm_basic_plan)
    endif()
endif()

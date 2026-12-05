cmake_minimum_required(VERSION 3.16)

if(CMAKE_HOST_APPLE)
    foreach(_dgu_tool ar ranlib)
        string(TOUPPER "${_dgu_tool}" _dgu_tool_upper)
        if(NOT CMAKE_${_dgu_tool_upper})
            find_program(_dgu_find_${_dgu_tool} NAMES ${_dgu_tool}
                PATHS /Library/Developer/CommandLineTools/usr/bin
                NO_DEFAULT_PATH)
            if(_dgu_find_${_dgu_tool})
                set(CMAKE_${_dgu_tool_upper} "${_dgu_find_${_dgu_tool}}" CACHE FILEPATH
                    "Command Line Tools ${_dgu_tool} binary" FORCE)
            endif()
        endif()
    endforeach()
endif()

project(dicom_guard
    VERSION 1.0.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(DICOM_GUARD_BUILD_TESTS "Build dicom_guard unit tests" ON)
option(DICOM_GUARD_BUILD_TOOLS "Build dicom-scan CLI and sample generator" ON)
option(DICOM_GUARD_BUILD_EXAMPLES "Build embedding example" ON)

add_library(dicom_guard STATIC
    src/dicom_guard.cpp
)

target_include_directories(dicom_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(dicom_guard PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(dicom_guard PRIVATE /W4 /permissive-)
else()
    target_compile_options(dicom_guard PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

set_target_properties(dicom_guard PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
)

if(DICOM_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(dicom_guard_tests
        tests/test_dicom_guard.cpp
    )

    target_link_libraries(dicom_guard_tests PRIVATE dicom_guard)
    target_compile_features(dicom_guard_tests PRIVATE cxx_std_17)

    if(MSVC)
        target_compile_options(dicom_guard_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(dicom_guard_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        )
    endif()

    set_target_properties(dicom_guard_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )

    add_test(
        NAME dicom_guard_unit_tests
        COMMAND dicom_guard_tests
    )
endif()

if(DICOM_GUARD_BUILD_TOOLS)
    add_executable(dicom-scan
        tools/dicom_scan.cpp
    )
    target_link_libraries(dicom-scan PRIVATE dicom_guard)
    target_compile_features(dicom-scan PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(dicom-scan PRIVATE /W4 /permissive-)
    else()
        target_compile_options(dicom-scan PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        )
    endif()
    set_target_properties(dicom-scan PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )

    add_executable(dicom_make_samples
        tools/make_samples.cpp
    )
    target_link_libraries(dicom_make_samples PRIVATE dicom_guard)
    target_compile_features(dicom_make_samples PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(dicom_make_samples PRIVATE /W4 /permissive-)
    else()
        target_compile_options(dicom_make_samples PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        )
    endif()
    set_target_properties(dicom_make_samples PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )

    add_custom_target(generate_samples
        COMMAND dicom_make_samples ${CMAKE_BINARY_DIR}/samples
        DEPENDS dicom_make_samples
        COMMENT "Generating compliant and attack DICOM sample files"
        VERBATIM
    )
endif()

if(DICOM_GUARD_BUILD_EXAMPLES)
    add_executable(dicom_guard_example
        examples/embed_example.cpp
    )
    target_link_libraries(dicom_guard_example PRIVATE dicom_guard)
    target_compile_features(dicom_guard_example PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(dicom_guard_example PRIVATE /W4 /permissive-)
    else()
        target_compile_options(dicom_guard_example PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        )
    endif()
    set_target_properties(dicom_guard_example PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    )
endif()

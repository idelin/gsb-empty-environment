cmake_minimum_required(VERSION 3.16)
project(acpi_dma_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
    execute_process(
        COMMAND "${CMAKE_AR}" --version
        RESULT_VARIABLE ACPI_DMA_AR_RESULT
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT ACPI_DMA_AR_RESULT EQUAL 0
       AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR
            "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "ACPI DMA archive tool" FORCE)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB
                "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "ACPI DMA archive index tool" FORCE)
        endif()
    endif()
endif()

option(ACPI_DMA_BUILD_TESTS "Build acpi_dma unit tests" ON)

add_library(acpi_dma
    src/acpi_dma.cpp
)
add_library(acpi_dma::acpi_dma ALIAS acpi_dma)

target_compile_features(acpi_dma PUBLIC cxx_std_17)

target_include_directories(acpi_dma
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(acpi_dma PRIVATE /W4 /WX)
else()
    target_compile_options(acpi_dma PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

if(ACPI_DMA_BUILD_TESTS)
    enable_testing()

    add_executable(acpi_dma_tests
        tests/test_acpi_dma.cpp
    )
    target_link_libraries(acpi_dma_tests PRIVATE acpi_dma::acpi_dma)

    if(MSVC)
        target_compile_options(acpi_dma_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(acpi_dma_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME acpi_dma_tests COMMAND acpi_dma_tests)
endif()

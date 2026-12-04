cmake_minimum_required(VERSION 3.16)
project(xtensa_mpu_engine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CTest)

if(APPLE)
    # Some command-line-tool installations leave /usr/bin/ar as a stub that
    # fails before the selected developer directory is configured. Ask the
    # compiler for the matching binutils instead.
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" -print-prog-name=ar
        OUTPUT_VARIABLE XTENSA_MPU_AR
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" -print-prog-name=ranlib
        OUTPUT_VARIABLE XTENSA_MPU_RANLIB
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(EXISTS "${XTENSA_MPU_AR}"
       AND (NOT EXISTS "${CMAKE_AR}" OR "${CMAKE_AR}" STREQUAL "/usr/bin/ar"))
        set(CMAKE_AR "${XTENSA_MPU_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${XTENSA_MPU_RANLIB}"
       AND (NOT EXISTS "${CMAKE_RANLIB}" OR "${CMAKE_RANLIB}" STREQUAL "/usr/bin/ranlib"))
        set(CMAKE_RANLIB "${XTENSA_MPU_RANLIB}" CACHE FILEPATH "Archive indexer"
            FORCE)
    endif()
endif()

add_library(xtensa_mpu
    src/xtensa_mpu.cpp
)
add_library(xtensa_mpu::xtensa_mpu ALIAS xtensa_mpu)

target_include_directories(xtensa_mpu
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(xtensa_mpu PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(xtensa_mpu PRIVATE /W4 /permissive-)
else()
    target_compile_options(xtensa_mpu PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wshadow
    )
endif()

if(BUILD_TESTING)
    add_executable(xtensa_mpu_tests
        tests/test_xtensa_mpu.cpp
    )
    target_link_libraries(xtensa_mpu_tests PRIVATE xtensa_mpu::xtensa_mpu)
    target_compile_features(xtensa_mpu_tests PRIVATE cxx_std_17)

    if(MSVC)
        target_compile_options(xtensa_mpu_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(xtensa_mpu_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wshadow
        )
    endif()

    add_test(NAME xtensa_mpu_tests COMMAND xtensa_mpu_tests)
endif()

install(TARGETS xtensa_mpu
    EXPORT xtensa_mpu_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT xtensa_mpu_targets
    FILE xtensa_mpuTargets.cmake
    NAMESPACE xtensa_mpu::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/xtensa_mpu
)

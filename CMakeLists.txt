cmake_minimum_required(VERSION 3.16)
project(p25_security CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    get_filename_component(_p25_cxx_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_p25_toolchain_bin_dir "${_p25_cxx_compiler_real}" DIRECTORY)
    if(EXISTS "${_p25_toolchain_bin_dir}/ar" AND
       (NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$"))
        set(CMAKE_AR "${_p25_toolchain_bin_dir}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_p25_toolchain_bin_dir}/ranlib" AND
       (NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$"))
        set(CMAKE_RANLIB "${_p25_toolchain_bin_dir}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

add_library(p25_security STATIC
    src/common.cpp
    src/aes.cpp
    src/lfsr.cpp
    src/frame.cpp
    src/sync.cpp
    src/lla.cpp
    src/security_context.cpp
)

add_library(p25::security ALIAS p25_security)

target_include_directories(p25_security
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(p25_security PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(p25_security PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

include(GNUInstallDirs)
install(TARGETS p25_security
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/p25_security
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    option(P25_SECURITY_BUILD_TESTS "Build p25_security unit tests" ON)
else()
    option(P25_SECURITY_BUILD_TESTS "Build p25_security unit tests" OFF)
endif()

if(P25_SECURITY_BUILD_TESTS)
    enable_testing()

    add_executable(p25_tests
        tests/main.cpp
        tests/test_aes.cpp
        tests/test_lfsr_mi.cpp
        tests/test_frames.cpp
        tests/test_lla.cpp
        tests/test_integration.cpp
    )

    target_link_libraries(p25_tests PRIVATE p25_security)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(p25_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
        )
    endif()

    add_test(NAME p25_unit_tests COMMAND p25_tests)
endif()

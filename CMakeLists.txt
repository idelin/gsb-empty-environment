cmake_minimum_required(VERSION 3.16)
project(w08_3e24d89700 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(nac_device_identity STATIC
    src/der.cpp
    src/device_identity.cpp
)

add_library(nac::device_identity ALIAS nac_device_identity)

target_include_directories(nac_device_identity PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(nac_device_identity PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(nac_device_identity PRIVATE /W4 /permissive-)
else()
    target_compile_options(nac_device_identity PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
    )
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(nac_device_identity_tests
        tests/test_device_identity.cpp
    )
    target_link_libraries(nac_device_identity_tests PRIVATE
        nac::device_identity
    )
    target_compile_features(nac_device_identity_tests PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(nac_device_identity_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(nac_device_identity_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
        )
    endif()

    add_test(
        NAME device_identity_unit_tests
        COMMAND nac_device_identity_tests
    )
endif()

install(TARGETS nac_device_identity
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
)
install(DIRECTORY include/nac
    DESTINATION include
    FILES_MATCHING PATTERN "*.hpp"
)

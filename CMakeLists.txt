cmake_minimum_required(VERSION 3.16)
project(w03_030bdcb942 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FWVERIFY_BUILD_TESTS "Build firmware verifier unit tests" ON)

add_library(firmware_verifier STATIC
    src/firmware_verifier.cpp
)
add_library(fwverify::firmware_verifier ALIAS firmware_verifier)

target_include_directories(firmware_verifier
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(firmware_verifier PUBLIC cxx_std_17)
set_target_properties(firmware_verifier PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

if(MSVC)
    target_compile_options(firmware_verifier PRIVATE /W4 /permissive-)
else()
    target_compile_options(firmware_verifier PRIVATE
        -Wall -Wextra -Wpedantic
    )
endif()

if(FWVERIFY_BUILD_TESTS)
    enable_testing()

    add_executable(firmware_verifier_tests
        tests/test_firmware_verifier.cpp
    )
    target_link_libraries(firmware_verifier_tests PRIVATE firmware_verifier)

    if(MSVC)
        target_compile_options(firmware_verifier_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(firmware_verifier_tests PRIVATE
            -Wall -Wextra -Wpedantic
        )
    endif()

    add_test(
        NAME firmware_verifier_unit_tests
        COMMAND firmware_verifier_tests
    )
endif()

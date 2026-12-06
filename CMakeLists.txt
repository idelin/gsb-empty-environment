cmake_minimum_required(VERSION 3.16)

project(cbass_firewall VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cbass_firewall STATIC
    src/firewall.cpp
)
add_library(cbass::firewall ALIAS cbass_firewall)

target_include_directories(cbass_firewall
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(cbass_firewall PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(cbass_firewall PRIVATE /W4)
else()
    target_compile_options(cbass_firewall PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wshadow
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(cbass_firewall_tests
        tests/firewall_tests.cpp
    )
    target_link_libraries(cbass_firewall_tests PRIVATE cbass_firewall)

    if(MSVC)
        target_compile_options(cbass_firewall_tests PRIVATE /W4)
    else()
        target_compile_options(cbass_firewall_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wconversion
            -Wshadow
        )
    endif()

    add_test(NAME cbass_firewall_tests
             COMMAND cbass_firewall_tests
    )
endif()

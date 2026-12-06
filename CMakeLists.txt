cmake_minimum_required(VERSION 3.16)

project(mavlink_guard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mavlink_guard
    src/mavlink_guard.cpp
)
add_library(mavlink_guard::mavlink_guard ALIAS mavlink_guard)

target_include_directories(mavlink_guard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(mavlink_guard PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mavlink_guard PRIVATE -Wall -Wextra -Wpedantic)
elseif(MSVC)
    target_compile_options(mavlink_guard PRIVATE /W4)
endif()

option(MAVLINK_GUARD_BUILD_TESTS "Build mavlink_guard unit tests" ON)

if(MAVLINK_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(mavlink_guard_tests
        tests/test_mavlink_guard.cpp
    )
    target_link_libraries(mavlink_guard_tests PRIVATE mavlink_guard)
    target_compile_features(mavlink_guard_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(mavlink_guard_tests PRIVATE
            -Wall -Wextra -Wpedantic
        )
    elseif(MSVC)
        target_compile_options(mavlink_guard_tests PRIVATE /W4)
    endif()

    add_test(NAME mavlink_guard_tests COMMAND mavlink_guard_tests)
endif()

include(GNUInstallDirs)
install(TARGETS mavlink_guard
    EXPORT mavlink_guardTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

cmake_minimum_required(VERSION 3.16)
project(wapi_security_frame CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WAPI_BUILD_TESTS "Build WAPI security frame unit tests" ON)

add_library(wapi_security
    src/sm4.cpp
    src/modes.cpp
    src/wpi.cpp
    src/wai.cpp
    src/status.cpp
)
target_include_directories(wapi_security PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(wapi_security PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(wapi_security PRIVATE /W4 /permissive-)
else()
    target_compile_options(wapi_security PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(WAPI_BUILD_TESTS)
    enable_testing()
    add_executable(wapi_tests
        tests/test_main.cpp
        tests/test_sm4.cpp
        tests/test_uint128.cpp
        tests/test_wpi.cpp
        tests/test_wai.cpp
    )
    target_link_libraries(wapi_tests PRIVATE wapi_security)
    add_test(NAME wapi_tests COMMAND wapi_tests)
endif()

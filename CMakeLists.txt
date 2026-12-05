cmake_minimum_required(VERSION 3.16)
project(w06_64c0bd9959 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(someipsec STATIC
    src/sha256.cpp
    src/hmac_sha256.cpp
    src/someip_header.cpp
    src/tp_reassembly.cpp
    src/sd_message.cpp
    src/session_tracker.cpp
    src/security_gateway.cpp
)
target_include_directories(someipsec PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(someipsec PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

set(SOMEIPSEC_TESTS
    crypto_test
    header_test
    tp_test
    sd_test
    gateway_test
)

foreach(test_name ${SOMEIPSEC_TESTS})
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE someipsec)
    target_include_directories(${test_name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

cmake_minimum_required(VERSION 3.16)
project(esp_security_wcl_pms VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

function(enable_strict_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    else()
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()
endfunction()

add_library(esp_security STATIC
    src/arbiter.cpp
    src/wcl.cpp
    src/pms.cpp
    src/gdma.cpp
)
add_library(esp_security::esp_security ALIAS esp_security)
target_include_directories(esp_security
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
enable_strict_warnings(esp_security)

include(CTest)
if(BUILD_TESTING)
    add_executable(esp_security_tests tests/test_security.cpp)
    target_link_libraries(esp_security_tests PRIVATE esp_security)
    target_include_directories(esp_security_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    enable_strict_warnings(esp_security_tests)

    add_test(NAME esp_security_tests COMMAND esp_security_tests)
endif()

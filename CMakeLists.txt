cmake_minimum_required(VERSION 3.16)
project(ospfv3_security LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    set(CLT_BIN_DIR "/Library/Developer/CommandLineTools/usr/bin")
    if(CMAKE_AR STREQUAL "/usr/bin/ar" AND EXISTS "${CLT_BIN_DIR}/ar")
        set(CMAKE_AR "${CLT_BIN_DIR}/ar" CACHE FILEPATH "ar" FORCE)
    endif()
    if(CMAKE_RANLIB STREQUAL "/usr/bin/ranlib" AND
       EXISTS "${CLT_BIN_DIR}/ranlib")
        set(CMAKE_RANLIB "${CLT_BIN_DIR}/ranlib" CACHE FILEPATH "ranlib" FORCE)
    endif()
    if(CMAKE_LINKER STREQUAL "/usr/bin/ld" AND EXISTS "${CLT_BIN_DIR}/ld")
        execute_process(
            COMMAND "${CMAKE_LINKER}" -v
            RESULT_VARIABLE OSPFV3_DEFAULT_LINKER_RESULT
            OUTPUT_QUIET
            ERROR_QUIET
        )
        if(NOT OSPFV3_DEFAULT_LINKER_RESULT EQUAL 0)
            set(CMAKE_LINKER "${CLT_BIN_DIR}/ld" CACHE FILEPATH "ld" FORCE)
        endif()
    endif()
endif()

add_library(ospfv3_security STATIC
    src/sha256.cpp
    src/ospfv3_security.cpp
)

target_include_directories(ospfv3_security
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(ospfv3_security PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(ospfv3_security PRIVATE /W4 /WX)
else()
    target_compile_options(ospfv3_security PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(ospfv3_security_tests
        tests/test_ospfv3_security.cpp
    )
    target_link_libraries(ospfv3_security_tests PRIVATE ospfv3_security)

    if(MSVC)
        target_compile_options(ospfv3_security_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(ospfv3_security_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()

    add_test(NAME ospfv3_security_tests COMMAND ospfv3_security_tests)
endif()

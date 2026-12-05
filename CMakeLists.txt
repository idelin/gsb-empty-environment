cmake_minimum_required(VERSION 3.16)
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_RPKI_RTR_CLANG_TOOL_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(NOT CMAKE_AR)
        set(CMAKE_AR "${_RPKI_RTR_CLANG_TOOL_BIN}/ar" CACHE FILEPATH "RPKI-RTR archiver" FORCE)
    endif()
    if(NOT CMAKE_RANLIB AND EXISTS "${_RPKI_RTR_CLANG_TOOL_BIN}/ranlib")
        set(CMAKE_RANLIB "${_RPKI_RTR_CLANG_TOOL_BIN}/ranlib" CACHE FILEPATH "RPKI-RTR ranlib" FORCE)
    endif()
endif()

project(w06_9823b0cac1 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(RPKI_RTR_BUILD_TESTS "Build RPKI-RTR self-contained tests" ON)

add_library(rpki_rtr STATIC
    src/rtr_codec.cpp
    src/rtr_session.cpp
)

target_include_directories(rpki_rtr PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(rpki_rtr PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()

if(RPKI_RTR_BUILD_TESTS)
    enable_testing()
    add_executable(rpki_rtr_tests tests/test_rtr.cpp)
    target_link_libraries(rpki_rtr_tests PRIVATE rpki_rtr)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(rpki_rtr_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Werror
        )
    endif()

    add_test(NAME rpki_rtr_self_tests COMMAND rpki_rtr_tests)
endif()

cmake_minimum_required(VERSION 3.16)
project(eap_gpsk LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (APPLE)
    find_program(GPSK_CLT_AR NAMES ar
        HINTS "/Library/Developer/CommandLineTools/usr/bin")
    find_program(GPSK_CLT_RANLIB NAMES ranlib
        HINTS "/Library/Developer/CommandLineTools/usr/bin")
    if (GPSK_CLT_AR AND GPSK_CLT_RANLIB)
        set(CMAKE_AR "${GPSK_CLT_AR}" CACHE FILEPATH "archiver" FORCE)
        set(CMAKE_RANLIB "${GPSK_CLT_RANLIB}" CACHE FILEPATH "ranlib" FORCE)
    endif()
endif()

add_library(gpsk STATIC
    src/aes.cpp
    src/cmac.cpp
    src/codec.cpp
    src/session.cpp
)

target_include_directories(gpsk
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if (MSVC)
    target_compile_options(gpsk PRIVATE /W4)
else()
    target_compile_options(gpsk PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if (BUILD_TESTING)
    add_executable(gpsk_tests tests/test_gpsk.cpp)
    target_link_libraries(gpsk_tests PRIVATE gpsk)
    add_test(NAME gpsk_tests COMMAND gpsk_tests)
endif()

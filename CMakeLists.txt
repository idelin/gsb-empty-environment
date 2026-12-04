cmake_minimum_required(VERSION 3.16)
project(eap_sake VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    find_program(SAKE_APPLE_AR NAMES ar
        PATHS "/Library/Developer/CommandLineTools/usr/bin"
        NO_DEFAULT_PATH)
    if(SAKE_APPLE_AR)
        set(CMAKE_CXX_ARCHIVE_CREATE "${SAKE_APPLE_AR} qc <TARGET> <OBJECTS>")
        set(CMAKE_CXX_ARCHIVE_APPEND "${SAKE_APPLE_AR} r <TARGET> <OBJECTS>")
        set(CMAKE_CXX_ARCHIVE_FINISH
            "/Library/Developer/CommandLineTools/usr/bin/ranlib <TARGET>")
    endif()
endif()

add_library(eap_sake
    src/crypto.cpp
    src/protocol.cpp
    src/state_machine.cpp
)
target_include_directories(eap_sake PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(eap_sake PRIVATE /W4)
else()
    target_compile_options(eap_sake PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(eap_sake_tests tests/test_sake.cpp)
    target_link_libraries(eap_sake_tests PRIVATE eap_sake)
    add_test(NAME eap_sake_tests COMMAND eap_sake_tests)
endif()

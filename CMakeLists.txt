cmake_minimum_required(VERSION 3.16)

# Some minimal macOS environments expose /usr/bin/ar as an xcode-select
# shim while the standalone Command Line Tools contain a working ar.
if(APPLE)
    find_program(PROFISAFE_COMMAND_LINE_AR
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    find_program(PROFISAFE_COMMAND_LINE_RANLIB
        NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(PROFISAFE_COMMAND_LINE_AR)
        set(CMAKE_AR "${PROFISAFE_COMMAND_LINE_AR}" CACHE FILEPATH "Static archive tool" FORCE)
    endif()
    if(PROFISAFE_COMMAND_LINE_RANLIB)
        set(CMAKE_RANLIB "${PROFISAFE_COMMAND_LINE_RANLIB}" CACHE FILEPATH "Archive index tool" FORCE)
    endif()
endif()

project(profisafe_v26_verifier LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(profisafe_v26 STATIC
    src/error.cpp
    src/crc.cpp
    src/parameters.cpp
    src/frame.cpp
    src/session.cpp
)

target_include_directories(profisafe_v26 PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(MSVC)
    target_compile_options(profisafe_v26 PRIVATE /W4 /permissive-)
else()
    target_compile_options(profisafe_v26 PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()

add_executable(profisafe_v26_tests
    tests/test_profisafe.cpp
)
target_link_libraries(profisafe_v26_tests PRIVATE profisafe_v26)
if(MSVC)
    target_compile_options(profisafe_v26_tests PRIVATE /W4 /permissive-)
else()
    target_compile_options(profisafe_v26_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_test(NAME profisafe_v26_tests
    COMMAND profisafe_v26_tests
)

add_executable(profisafe_v26_demo
    examples/basic_cycle.cpp
)
target_link_libraries(profisafe_v26_demo PRIVATE profisafe_v26)
if(MSVC)
    target_compile_options(profisafe_v26_demo PRIVATE /W4 /permissive-)
else()
    target_compile_options(profisafe_v26_demo PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

include(GNUInstallDirs)
install(TARGETS profisafe_v26
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/profisafe_v26"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    FILES_MATCHING PATTERN "*.hpp"
)

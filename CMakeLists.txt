cmake_minimum_required(VERSION 3.16)

# On some macOS sandbox images the compiler is reachable through a symlinked
# PATH entry while /usr/bin/ar and /usr/bin/ranlib are the xcode-select
# shims that fail when no developer directory is selected. Prefer the
# binutils shipped with the Command Line Tools; fall back to PATH elsewhere
# (e.g. Linux CI where /usr/bin/ar is the real archiver).
find_program(LMP_AR_BIN NAMES ar
    HINTS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
if(NOT LMP_AR_BIN)
    find_program(LMP_AR_BIN NAMES ar)
endif()
find_program(LMP_RANLIB_BIN NAMES ranlib
    HINTS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
if(NOT LMP_RANLIB_BIN)
    find_program(LMP_RANLIB_BIN NAMES ranlib)
endif()
if(LMP_AR_BIN)
    set(CMAKE_AR "${LMP_AR_BIN}" CACHE FILEPATH "Static library archiver" FORCE)
endif()
if(LMP_RANLIB_BIN)
    set(CMAKE_RANLIB "${LMP_RANLIB_BIN}" CACHE FILEPATH "Static library ranlib" FORCE)
endif()

project(w03_6e79316ccb CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# The library and tests are held to the exact warning bar required by the
# task: -std=c++17 -Wall -Wextra -Wconversion -Werror.
set(LMP_WARNING_FLAGS
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(lmpverify STATIC
    src/sha256.cpp
    src/wire.cpp
    src/auth.cpp
    src/control_channel.cpp
    src/verify.cpp
    src/controller.cpp)

target_include_directories(lmpverify PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

target_compile_options(lmpverify PRIVATE ${LMP_WARNING_FLAGS})

add_executable(lmp_tests tests/test_lmp.cpp)
target_link_libraries(lmp_tests PRIVATE lmpverify)
target_compile_options(lmp_tests PRIVATE ${LMP_WARNING_FLAGS})

enable_testing()
add_test(NAME lmp_unit_tests
         COMMAND lmp_tests
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# Convenience target: build and run the offline suite.
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS lmp_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Building and running LMP offline unit tests")

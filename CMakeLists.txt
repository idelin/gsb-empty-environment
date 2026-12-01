cmake_minimum_required(VERSION 3.16)
project(w02_e0c96c04c0 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On some macOS sandboxes /usr/bin/ar is an xcode-select shim that fails when
# no Xcode developer directory is active.  Prefer the Command Line Tools
# archiver when it is available; normal PATH lookup is used everywhere else.
if(APPLE)
    find_program(JBD2_CLT_AR NAMES ar
        HINTS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(JBD2_CLT_AR)
        set(CMAKE_AR "${JBD2_CLT_AR}" CACHE FILEPATH "Archiver" FORCE)
        find_program(JBD2_CLT_RANLIB NAMES ranlib
            HINTS /Library/Developer/CommandLineTools/usr/bin
            NO_DEFAULT_PATH)
        if(JBD2_CLT_RANLIB)
            set(CMAKE_RANLIB "${JBD2_CLT_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The library must compile cleanly with the mandated strict flag set.  These
# flags apply to every target (library, unit tests and CLI).
set(JBD2_STRICT_WARNINGS
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
    -Wshadow
    -Wold-style-cast
)

add_library(jbd2 STATIC
    src/crc32c.cpp
    src/jbd2.cpp
)
target_include_directories(jbd2 PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(jbd2 PRIVATE ${JBD2_STRICT_WARNINGS})

add_executable(jbd2_tests tests/test_jbd2.cpp)
target_link_libraries(jbd2_tests PRIVATE jbd2)
target_compile_options(jbd2_tests PRIVATE ${JBD2_STRICT_WARNINGS})

add_executable(jbd2_verify tools/jbd2_verify.cpp)
target_link_libraries(jbd2_verify PRIVATE jbd2)
target_compile_options(jbd2_verify PRIVATE ${JBD2_STRICT_WARNINGS})

enable_testing()

add_test(NAME jbd2_unit_tests
    COMMAND jbd2_tests
)

add_test(NAME jbd2_cli_smoke
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.sh
            $<TARGET_FILE:jbd2_tests>
            $<TARGET_FILE:jbd2_verify>
            ${CMAKE_BINARY_DIR}/fixtures
)

# Convenience target: build and run the full unit suite.
add_custom_target(check COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS jbd2_tests jbd2_verify
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)

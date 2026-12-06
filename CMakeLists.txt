cmake_minimum_required(VERSION 3.16)

if(APPLE)
    find_program(H2_APPLE_AR
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(H2_APPLE_AR AND NOT CMAKE_AR)
        set(CMAKE_AR "${H2_APPLE_AR}" CACHE FILEPATH "Static archive tool" FORCE)
    endif()
    find_program(H2_APPLE_RANLIB
        NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(H2_APPLE_RANLIB AND NOT CMAKE_RANLIB)
        set(CMAKE_RANLIB "${H2_APPLE_RANLIB}" CACHE FILEPATH "Static archive index tool" FORCE)
    endif()
endif()

project(w06_65e8ecf755 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(hammer2_audit STATIC
    src/hammer2_audit.cpp
)
target_include_directories(hammer2_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
set_target_properties(hammer2_audit PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)
target_compile_options(hammer2_audit PRIVATE -Wall -Wextra)

add_executable(hammer2_audit_cli
    tools/hammer2_audit_main.cpp
)
target_link_libraries(hammer2_audit_cli PRIVATE hammer2_audit)
target_compile_options(hammer2_audit_cli PRIVATE -Wall -Wextra)

enable_testing()

add_executable(hammer2_audit_tests
    tests/test_hammer2_audit.cpp
)
target_link_libraries(hammer2_audit_tests PRIVATE hammer2_audit)
target_compile_options(hammer2_audit_tests PRIVATE -Wall -Wextra)

add_test(
    NAME hammer2_audit_unit_tests
    COMMAND hammer2_audit_tests
)

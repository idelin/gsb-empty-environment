cmake_minimum_required(VERSION 3.16)
project(arinc823_ams_engine VERSION 1.0.0 LANGUAGES CXX)

if(APPLE)
    find_program(AMS_AR_EXECUTABLE NAMES ar
        PATHS
            /Library/Developer/CommandLineTools/usr/bin
            /Applications/Xcode.app/Contents/Developer/usr/bin
        NO_DEFAULT_PATH
    )
    find_program(AMS_RANLIB_EXECUTABLE NAMES ranlib
        PATHS
            /Library/Developer/CommandLineTools/usr/bin
            /Applications/Xcode.app/Contents/Developer/usr/bin
        NO_DEFAULT_PATH
    )
    if(AMS_AR_EXECUTABLE)
        set(CMAKE_AR "${AMS_AR_EXECUTABLE}" CACHE FILEPATH "Static archive tool" FORCE)
    endif()
    if(AMS_RANLIB_EXECUTABLE)
        set(CMAKE_RANLIB "${AMS_RANLIB_EXECUTABLE}" CACHE FILEPATH "Static archive index tool" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ams823 STATIC
    src/crypto.cpp
    src/ams823.cpp
)

target_include_directories(ams823 PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(ams823 PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

add_executable(test_ams823 tests/test_ams823.cpp)
target_link_libraries(test_ams823 PRIVATE ams823)

target_compile_options(test_ams823 PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

enable_testing()
add_test(NAME ams823_unit_tests COMMAND test_ams823)

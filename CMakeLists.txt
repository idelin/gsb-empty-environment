cmake_minimum_required(VERSION 3.16)
project(w02_f62b6dbd52 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    set(_vsw_clt_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_vsw_clt_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_vsw_clt_ar}")
        set(CMAKE_AR "${_vsw_clt_ar}" CACHE FILEPATH "Static archive archiver" FORCE)
        set(CMAKE_RANLIB "${_vsw_clt_ranlib}" CACHE FILEPATH "Static archive indexer" FORCE)
        set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>")
        set(CMAKE_CXX_ARCHIVE_APPEND "<CMAKE_AR> q <TARGET> <LINK_FLAGS> <OBJECTS>")
        set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> <TARGET>")
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(VSW_GUARD_WARNING_FLAGS
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(vswitch_guard STATIC
    src/guard.cpp
)
target_include_directories(vswitch_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(vswitch_guard PRIVATE ${VSW_GUARD_WARNING_FLAGS})

add_executable(test_vswitch_guard
    tests/test_guard.cpp
)
target_include_directories(test_vswitch_guard PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(test_vswitch_guard PRIVATE vswitch_guard)
target_compile_options(test_vswitch_guard PRIVATE ${VSW_GUARD_WARNING_FLAGS})

enable_testing()
add_test(NAME vswitch_guard_unit_tests
         COMMAND test_vswitch_guard)

add_executable(vswitch_guard_cli
    tools/frame_check.cpp
)
target_include_directories(vswitch_guard_cli PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(vswitch_guard_cli PRIVATE vswitch_guard)
target_compile_options(vswitch_guard_cli PRIVATE ${VSW_GUARD_WARNING_FLAGS})

add_executable(vswitch_sample_frames
    tools/sample_frames.cpp
)
target_include_directories(vswitch_sample_frames PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(vswitch_sample_frames PRIVATE vswitch_guard)
target_compile_options(vswitch_sample_frames PRIVATE ${VSW_GUARD_WARNING_FLAGS})

add_executable(vswitch_quickstart
    examples/quickstart.cpp
)
target_include_directories(vswitch_quickstart PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(vswitch_quickstart PRIVATE vswitch_guard)
target_compile_options(vswitch_quickstart PRIVATE ${VSW_GUARD_WARNING_FLAGS})

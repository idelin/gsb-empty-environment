cmake_minimum_required(VERSION 3.16)
project(jffs2_ota_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar" AND
   CMAKE_AR STREQUAL "/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "" FORCE)
endif()
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib" AND
   CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "" FORCE)
endif()

add_library(jffs2_analyzer STATIC src/jffs2_analyzer.cpp)
target_include_directories(jffs2_analyzer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(jffs2_audit_cli tools/jffs2_audit_cli.cpp)
target_link_libraries(jffs2_audit_cli PRIVATE jffs2_analyzer)

enable_testing()

add_executable(jffs2_analyzer_tests tests/test_jffs2_analyzer.cpp)
target_link_libraries(jffs2_analyzer_tests PRIVATE jffs2_analyzer)
add_test(NAME jffs2_analyzer_tests COMMAND jffs2_analyzer_tests)

if(MSVC)
    target_compile_options(jffs2_analyzer PRIVATE /W4)
    target_compile_options(jffs2_audit_cli PRIVATE /W4)
    target_compile_options(jffs2_analyzer_tests PRIVATE /W4)
else()
    target_compile_options(jffs2_analyzer PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(jffs2_audit_cli PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(jffs2_analyzer_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

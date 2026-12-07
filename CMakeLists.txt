cmake_minimum_required(VERSION 3.16)
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
endif()

project(w08_fa6969d5e5 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(sqlite_guard STATIC src/sqlite_guard.cpp)
target_include_directories(sqlite_guard PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(sqlite_guard PRIVATE -Wall -Wextra -Wpedantic)
set_target_properties(sqlite_guard PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(sqlite_guard_scan tools/sqlite_guard_scan.cpp)
target_link_libraries(sqlite_guard_scan PRIVATE sqlite_guard)
target_compile_options(sqlite_guard_scan PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(sqlite_guard_tests tests/test_sqlite_guard.cpp)
target_link_libraries(sqlite_guard_tests PRIVATE sqlite_guard)
target_compile_options(sqlite_guard_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME sqlite_guard_tests COMMAND sqlite_guard_tests)

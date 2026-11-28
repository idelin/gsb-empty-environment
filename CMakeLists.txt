cmake_minimum_required(VERSION 3.16)
project(w29_57388fdb7b CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Embeddable static library: public headers under include/, implementation
# under src/, no third-party dependencies.
add_library(tzc400 STATIC
    src/model.cpp
    src/parser.cpp
    src/permission.cpp
    src/audit.cpp
)
target_include_directories(tzc400 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(tzc400 PUBLIC cxx_std_17)

# Zero-warning gate mandated by the project.
set(TZC400_STRICT_OPTIONS
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
)
target_compile_options(tzc400 PRIVATE ${TZC400_STRICT_OPTIONS})

enable_testing()
add_executable(tzc400_tests
    tests/test_main.cpp
)
target_link_libraries(tzc400_tests PRIVATE tzc400)
target_compile_options(tzc400_tests PRIVATE ${TZC400_STRICT_OPTIONS})
add_test(NAME tzc400_tests COMMAND tzc400_tests)

cmake_minimum_required(VERSION 3.16)
project(smmuv3_emulator CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(smmuv3 INTERFACE)
add_library(smmuv3::smmuv3 ALIAS smmuv3)
target_include_directories(smmuv3 INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(smmuv3 INTERFACE cxx_std_17)
target_compile_options(smmuv3 INTERFACE
    -Wall -Wextra -Wconversion -Werror)

enable_testing()

add_executable(smmuv3_tests tests/test_smmuv3.cpp)
target_link_libraries(smmuv3_tests PRIVATE smmuv3)

add_test(NAME smmuv3_tests COMMAND smmuv3_tests)

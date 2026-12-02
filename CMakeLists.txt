cmake_minimum_required(VERSION 3.16)
project(ps_001b899cac CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gsb_timing_wheel INTERFACE)
target_include_directories(gsb_timing_wheel INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

enable_testing()

add_executable(timing_wheel_differential tests/differential_test.cpp)
target_link_libraries(timing_wheel_differential PRIVATE gsb_timing_wheel)
target_compile_options(timing_wheel_differential PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME timing_wheel_differential COMMAND timing_wheel_differential)

add_executable(timing_wheel_stress tests/differential_test.cpp)
target_link_libraries(timing_wheel_stress PRIVATE gsb_timing_wheel)
target_compile_options(timing_wheel_stress PRIVATE -O2 -Wall -Wextra)
add_test(NAME timing_wheel_stress COMMAND timing_wheel_stress --stress)

add_executable(timing_wheel_signed_test tests/signed_differential_test.cpp)
target_link_libraries(timing_wheel_signed_test PRIVATE gsb_timing_wheel)
target_compile_options(timing_wheel_signed_test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME timing_wheel_signed_test COMMAND timing_wheel_signed_test)

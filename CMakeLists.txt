cmake_minimum_required(VERSION 3.16)
project(rdma_sim CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rdma_sim INTERFACE)
add_library(rdma_sim::rdma_sim ALIAS rdma_sim)
target_include_directories(rdma_sim INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
find_package(Threads REQUIRED)
target_link_libraries(rdma_sim INTERFACE Threads::Threads)

add_executable(rdma_sim_tests
    tests/test_interval_tree.cpp
    tests/test_main.cpp
    tests/test_mr.cpp
    tests/test_odp.cpp
    tests/test_remote_notifier.cpp
    tests/test_srq.cpp
    tests/test_advise.cpp)
target_link_libraries(rdma_sim_tests PRIVATE rdma_sim)
target_compile_options(rdma_sim_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror -Wsign-conversion)

add_executable(rdma_sim_audit tests/stress_audit.cpp)
target_link_libraries(rdma_sim_audit PRIVATE rdma_sim)
target_compile_options(rdma_sim_audit PRIVATE
    -Wall -Wextra -Wconversion -Werror -Wsign-conversion)

add_executable(rdma_sim_example examples/example_usage.cpp)
target_link_libraries(rdma_sim_example PRIVATE rdma_sim)
target_compile_options(rdma_sim_example PRIVATE
    -Wall -Wextra -Wconversion -Werror -Wsign-conversion)

enable_testing()
add_test(NAME unit_tests COMMAND rdma_sim_tests)
add_test(NAME stress_audit COMMAND rdma_sim_audit)

cmake_minimum_required(VERSION 3.16)
project(w04_dff960315d CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(iopmp_policy INTERFACE)
target_include_directories(iopmp_policy INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(iopmp_policy INTERFACE -Wall -Wextra -Werror)
endif()

enable_testing()

add_executable(test_address_entry tests/test_address_entry.cpp)
target_link_libraries(test_address_entry PRIVATE iopmp_policy)
target_include_directories(test_address_entry PRIVATE tests)
add_test(NAME address_entry COMMAND test_address_entry)

add_executable(test_domain_iopmp tests/test_domain_iopmp.cpp)
target_link_libraries(test_domain_iopmp PRIVATE iopmp_policy)
target_include_directories(test_domain_iopmp PRIVATE tests)
add_test(NAME domain_iopmp COMMAND test_domain_iopmp)

add_executable(test_secure_boot tests/test_secure_boot.cpp)
target_link_libraries(test_secure_boot PRIVATE iopmp_policy)
target_include_directories(test_secure_boot PRIVATE tests)
add_test(NAME secure_boot COMMAND test_secure_boot)

add_executable(secure_boot_demo examples/secure_boot_demo.cpp)
target_link_libraries(secure_boot_demo PRIVATE iopmp_policy)

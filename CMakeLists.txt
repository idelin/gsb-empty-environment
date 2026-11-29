cmake_minimum_required(VERSION 3.16)
project(usns_audit LANGUAGES CXX)

add_library(usns_audit STATIC
  src/types.cpp
  src/map_validator.cpp
  src/namespace_tree.cpp
  src/id_resolver.cpp
  src/policy_audit.cpp)

target_include_directories(usns_audit PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_features(usns_audit PUBLIC cxx_std_17)
target_compile_options(usns_audit PRIVATE
  -Wall -Wextra -Wconversion -Werror)

enable_testing()

add_executable(usns_audit_tests tests/test_audit.cpp)
target_link_libraries(usns_audit_tests PRIVATE usns_audit)
target_compile_options(usns_audit_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror)

add_test(NAME usns_audit_tests COMMAND usns_audit_tests)

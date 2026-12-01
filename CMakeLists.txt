cmake_minimum_required(VERSION 3.16)
project(w01_ec789199c0 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Header-only audit library.
add_library(xfrm_audit INTERFACE)
target_include_directories(xfrm_audit INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(xfrm_audit INTERFACE cxx_std_17)

enable_testing()

add_executable(xfrm_audit_tests
  tests/main.cpp
  tests/test_u128_prefix.cpp
  tests/test_cube.cpp
  tests/test_shadow.cpp
  tests/test_sa.cpp
  tests/test_tenant_asym.cpp
)
target_link_libraries(xfrm_audit_tests PRIVATE xfrm_audit)
target_include_directories(xfrm_audit_tests PRIVATE tests)
target_compile_options(xfrm_audit_tests PRIVATE -Wall -Wextra -Wconversion -Werror)

add_test(NAME xfrm_audit_tests COMMAND xfrm_audit_tests)

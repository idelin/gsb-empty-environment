cmake_minimum_required(VERSION 3.16)
project(w30_78c93296cb CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Header-only, zero-dependency MPK/PKU verification library.
add_library(mpk_audit INTERFACE)
target_include_directories(mpk_audit INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(mpk_audit INTERFACE cxx_std_17)

# Self-contained unit tests. The strict warning set mirrors the required
# -Wall -Wextra -Wconversion -Werror acceptance criteria.
option(MPK_AUDIT_BUILD_TESTS "Build MPK audit unit tests" ON)
if(MPK_AUDIT_BUILD_TESTS)
  enable_testing()
  add_executable(mpk_audit_tests
    tests/main.cpp
    tests/test_pte_pkru.cpp
    tests/test_page_walk.cpp
    tests/test_scanner.cpp
    tests/test_audit.cpp
  )
  target_link_libraries(mpk_audit_tests PRIVATE mpk_audit)
  target_include_directories(mpk_audit_tests PRIVATE tests)
  target_compile_options(mpk_audit_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror
  )
  add_test(NAME mpk_audit_tests COMMAND mpk_audit_tests)
endif()

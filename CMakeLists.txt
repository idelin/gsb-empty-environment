cmake_minimum_required(VERSION 3.16)

# On minimal CI images /usr/bin/ar is an xcrun shim without a registered
# developer directory. The repository ships direct cctools wrappers so the
# static library can be archived without a full Xcode installation.
if(NOT CMAKE_AR AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/tools/ar")
  set(CMAKE_AR "${CMAKE_CURRENT_LIST_DIR}/tools/ar"
      CACHE FILEPATH "Archiver used for static libraries")
endif()
if(NOT CMAKE_RANLIB AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/tools/ranlib")
  set(CMAKE_RANLIB "${CMAKE_CURRENT_LIST_DIR}/tools/ranlib"
      CACHE FILEPATH "Ranlib used for static libraries")
endif()

project(w01_19417a5929 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Zero third-party dependencies: the library only uses the C++17 standard
# library, and the unit tests use a small built-in assertion harness.
add_library(cgbpf_audit STATIC
  src/audit.cpp
)
target_include_directories(cgbpf_audit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(cgbpf_audit PUBLIC cxx_std_17)
target_compile_options(cgbpf_audit PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()

add_executable(cgbpf_audit_tests
  tests/test_main.cpp
  tests/test_topology.cpp
  tests/test_effective.cpp
  tests/test_closure.cpp
)
target_include_directories(cgbpf_audit_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_compile_features(cgbpf_audit_tests PRIVATE cxx_std_17)
target_compile_options(cgbpf_audit_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)
target_link_libraries(cgbpf_audit_tests PRIVATE cgbpf_audit)

add_test(NAME cgbpf_audit_tests COMMAND cgbpf_audit_tests)

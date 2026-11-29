cmake_minimum_required(VERSION 3.16)
project(riscv_hv_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(riscv_hv_audit STATIC src/riscv_hv_audit.cpp)
add_library(riscv_hv_audit::riscv_hv_audit ALIAS riscv_hv_audit)

target_include_directories(
  riscv_hv_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(
    riscv_hv_audit
    PRIVATE -Wall -Wextra -Wconversion -Werror
  )
endif()

include(CTest)

if(BUILD_TESTING)
  add_executable(riscv_hv_audit_tests tests/test_riscv_hv_audit.cpp)
  target_link_libraries(riscv_hv_audit_tests PRIVATE riscv_hv_audit)

  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
      riscv_hv_audit_tests
      PRIVATE -Wall -Wextra -Wconversion -Werror
    )
  endif()

  add_test(NAME riscv_hv_audit_tests COMMAND riscv_hv_audit_tests)
endif()

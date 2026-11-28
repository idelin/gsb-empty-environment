cmake_minimum_required(VERSION 3.16)

project(acpi_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(acpi_audit STATIC src/acpi_audit.cpp)
add_library(acpi_audit::acpi_audit ALIAS acpi_audit)

target_compile_features(acpi_audit PUBLIC cxx_std_17)

target_include_directories(
  acpi_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(acpi_audit PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(acpi_audit_tests tests/acpi_audit_tests.cpp)
  target_link_libraries(acpi_audit_tests PRIVATE acpi_audit)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
      acpi_audit_tests PRIVATE -Wall -Wextra -Wconversion -Werror
    )
  endif()
  add_test(NAME acpi_audit_tests COMMAND acpi_audit_tests)
endif()

cmake_minimum_required(VERSION 3.16)
project(ubifs_static_audit CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

function(ubifs_audit_apply_warnings target)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${target} PRIVATE
      -Wall -Wextra -Wpedantic -Wshadow
    )
  endif()
endfunction()

add_library(ubifs_audit STATIC
  src/ubifs_audit.cpp
)
target_include_directories(ubifs_audit PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
ubifs_audit_apply_warnings(ubifs_audit)

install(TARGETS ubifs_audit
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/ubifs_audit/ubifs_audit.hpp"
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ubifs_audit"
)

add_executable(ubifs_audit_cli tools/ubifs_audit_cli.cpp)
target_link_libraries(ubifs_audit_cli PRIVATE ubifs_audit)
ubifs_audit_apply_warnings(ubifs_audit_cli)

enable_testing()
add_executable(ubifs_audit_tests tests/test_ubifs_audit.cpp)
target_link_libraries(ubifs_audit_tests PRIVATE ubifs_audit)
ubifs_audit_apply_warnings(ubifs_audit_tests)
add_test(NAME ubifs_audit_unit COMMAND ubifs_audit_tests)

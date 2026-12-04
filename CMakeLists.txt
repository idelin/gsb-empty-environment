# zigbee_audit - zero-dependency C++17 Zigbee 3.0 NWK/APS security audit library
cmake_minimum_required(VERSION 3.16)
project(zigbee_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# On some macOS/CLT-only provisioned environments /usr/bin/ar and
# /usr/bin/ranlib are xcode-select shims that fail with "No developer tools
# were found" when no active developer directory is configured. When the
# Command Line Tools archive tools are present, prefer them so the static
# archive step works without requiring xcode-select setup. On normal
# toolchains the detected ar is used unchanged.
if(APPLE)
  find_program(_ZIGBEE_AUDIT_AR NAMES ar)
  find_program(_ZIGBEE_AUDIT_RANLIB NAMES ranlib)
  if(_ZIGBEE_AUDIT_AR STREQUAL "/usr/bin/ar"
     AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
      set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
          CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

option(ZIGBEE_AUDIT_BUILD_TESTS "Build the zigbee_audit test suite" ON)
option(ZIGBEE_AUDIT_BUILD_EXAMPLES "Build the demo example" ON)

add_library(zigbee_audit STATIC
  src/ccm_star.cpp
  src/frame_parser.cpp
  src/audit_engine.cpp
)
add_library(zigbee_audit::zigbee_audit ALIAS zigbee_audit)

target_include_directories(zigbee_audit PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(zigbee_audit PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(ZIGBEE_AUDIT_BUILD_TESTS)
  enable_testing()
  add_executable(zigbee_audit_tests tests/test_zigbee_audit.cpp)
  target_link_libraries(zigbee_audit_tests PRIVATE zigbee_audit)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(zigbee_audit_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME zigbee_audit_tests COMMAND zigbee_audit_tests)

  # Convenience target: build and run the suite.
  add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS zigbee_audit_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    VERBATIM
  )
endif()

if(ZIGBEE_AUDIT_BUILD_EXAMPLES)
  add_executable(zigbee_audit_demo examples/demo_audit.cpp)
  target_link_libraries(zigbee_audit_demo PRIVATE zigbee_audit)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(zigbee_audit_demo PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS zigbee_audit
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/zigbee_audit
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

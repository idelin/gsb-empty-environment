cmake_minimum_required(VERSION 3.16)

# Some minimal macOS command-line environments expose /usr/bin/ar as an
# xcode-select shim without a usable active developer directory.  Prefer the
# real Command Line Tools archive binary when it is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archive tool" FORCE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
  endif()
endif()

project(beam_audit CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(beam_audit STATIC
  src/byte_reader.cpp
  src/compact.cpp
  src/iff.cpp
  src/tables.cpp
  src/code.cpp
  src/control_flow.cpp
  src/audit.cpp
)

target_include_directories(beam_audit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
  target_compile_options(beam_audit PRIVATE /W4 /permissive-)
else()
  target_compile_options(beam_audit PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

option(BEAM_AUDIT_BUILD_TESTS "Build BEAM audit unit tests" ON)
if(BEAM_AUDIT_BUILD_TESTS)
  enable_testing()
  add_executable(beam_audit_tests
    tests/test_main.cpp
  )
  target_link_libraries(beam_audit_tests PRIVATE beam_audit)
  target_include_directories(beam_audit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_include_directories(beam_audit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  if(MSVC)
    target_compile_options(beam_audit_tests PRIVATE /W4)
  else()
    target_compile_options(beam_audit_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME beam_audit_unit_tests COMMAND beam_audit_tests)
endif()

option(BEAM_AUDIT_BUILD_CLI "Build the offline BEAM audit CLI" ON)
if(BEAM_AUDIT_BUILD_CLI)
  add_executable(beam_audit_cli tools/beam_audit_cli.cpp)
  target_link_libraries(beam_audit_cli PRIVATE beam_audit)
  if(MSVC)
    target_compile_options(beam_audit_cli PRIVATE /W4)
  else()
    target_compile_options(beam_audit_cli PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS beam_audit
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/beam_audit DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

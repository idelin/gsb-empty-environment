cmake_minimum_required(VERSION 3.16)
project(oat_audit VERSION 1.0.0 LANGUAGES CXX)

option(OAT_AUDIT_BUILD_TESTS "Build the OAT audit unit tests" ON)
option(OAT_AUDIT_ENABLE_SANITIZERS "Enable address/undefined sanitizers" OFF)

include(GNUInstallDirs)

add_library(oat_audit STATIC
  src/elf_parser.cpp
  src/hashes.cpp
  src/oat_parser.cpp
)
add_library(oat_audit::oat_audit ALIAS oat_audit)

target_compile_features(oat_audit PUBLIC cxx_std_17)
set_target_properties(oat_audit PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(oat_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
  target_compile_options(oat_audit PRIVATE /W4 /WX /permissive-)
else()
  target_compile_options(oat_audit PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
endif()

if(OAT_AUDIT_ENABLE_SANITIZERS AND NOT MSVC)
  target_compile_options(oat_audit PRIVATE
    -fsanitize=address,undefined
    -fno-omit-frame-pointer
  )
  target_link_options(oat_audit PUBLIC
    -fsanitize=address,undefined
  )
endif()

install(TARGETS oat_audit
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(OAT_AUDIT_BUILD_TESTS)
  enable_testing()
  add_executable(oat_audit_tests
    tests/oat_fixture.cpp
    tests/oat_audit_test.cpp
  )
  target_link_libraries(oat_audit_tests PRIVATE oat_audit::oat_audit)
  if(MSVC)
    target_compile_options(oat_audit_tests PRIVATE /W4 /WX /permissive-)
  else()
    target_compile_options(oat_audit_tests PRIVATE
      -std=c++17
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
  add_test(NAME oat_audit_tests COMMAND oat_audit_tests)
endif()

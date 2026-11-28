cmake_minimum_required(VERSION 3.16)

project(pcapng_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
  execute_process(
    COMMAND "${CMAKE_AR}" --version
    RESULT_VARIABLE PCAPNG_AUDIT_AR_PROBE
    OUTPUT_QUIET
    ERROR_QUIET
  )
  if(NOT PCAPNG_AUDIT_AR_PROBE EQUAL 0)
    set(PCAPNG_AUDIT_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${PCAPNG_AUDIT_CLT_BIN}/ar")
      set(CMAKE_AR "${PCAPNG_AUDIT_CLT_BIN}/ar" CACHE FILEPATH
          "Archiver fallback for command-line tools without xcode-select" FORCE)
    endif()
    if(EXISTS "${PCAPNG_AUDIT_CLT_BIN}/ranlib")
      set(CMAKE_RANLIB "${PCAPNG_AUDIT_CLT_BIN}/ranlib" CACHE FILEPATH
          "Ranlib fallback for command-line tools without xcode-select" FORCE)
    endif()
  endif()
endif()

add_library(pcapng_audit STATIC src/audit.cpp)
add_library(pcapng::audit ALIAS pcapng_audit)

target_include_directories(
  pcapng_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(
    pcapng_audit
    PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
  )
endif()

include(CTest)
include(GNUInstallDirs)

if(BUILD_TESTING)
  add_executable(pcapng_audit_tests tests/audit_tests.cpp)
  target_link_libraries(pcapng_audit_tests PRIVATE pcapng_audit)

  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
      pcapng_audit_tests
      PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
  endif()

  add_test(NAME pcapng_audit_tests COMMAND pcapng_audit_tests)
endif()

install(
  TARGETS pcapng_audit
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(
  DIRECTORY include/
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

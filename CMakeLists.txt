cmake_minimum_required(VERSION 3.16)

project(elf_audit VERSION 1.0.0 LANGUAGES CXX)

# Some command-line-only macOS setups have clang available without a valid
# xcode-select target. The /usr/bin/ar shim then fails even though the real
# CommandLineTools archiver is present, so fall back to it in that case.
if(APPLE)
  execute_process(
    COMMAND /usr/bin/xcrun --find ar
    RESULT_VARIABLE _elf_audit_xcrun_result
    OUTPUT_QUIET
    ERROR_QUIET
  )
  if(NOT _elf_audit_xcrun_result EQUAL 0)
    set(_elf_audit_clt_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_elf_audit_clt_ranlib
        "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_elf_audit_clt_ar}" AND EXISTS "${_elf_audit_clt_ranlib}")
      set(CMAKE_AR "${_elf_audit_clt_ar}" CACHE FILEPATH
          "ELF audit archiver" FORCE)
      set(CMAKE_RANLIB "${_elf_audit_clt_ranlib}" CACHE FILEPATH
          "ELF audit ranlib" FORCE)
    endif()
  endif()
endif()

add_library(elf_audit STATIC src/elf_audit.cpp)
add_library(elf_audit::elf_audit ALIAS elf_audit)

target_compile_features(elf_audit PUBLIC cxx_std_17)
set_target_properties(elf_audit PROPERTIES
  CXX_EXTENSIONS OFF
  POSITION_INDEPENDENT_CODE ON
)
target_include_directories(elf_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

function(elf_audit_enable_strict_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /WX)
  else()
    target_compile_options(${target} PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
endfunction()

elf_audit_enable_strict_warnings(elf_audit)

include(CTest)
if(BUILD_TESTING)
  add_executable(elf_audit_tests tests/elf_audit_tests.cpp)
  target_link_libraries(elf_audit_tests PRIVATE elf_audit::elf_audit)
  elf_audit_enable_strict_warnings(elf_audit_tests)
  add_test(NAME elf_audit_tests COMMAND elf_audit_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

configure_package_config_file(
  cmake/elf_auditConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/elf_auditConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/elf_audit
)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/elf_auditConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion
)

install(TARGETS elf_audit
  EXPORT elf_auditTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT elf_auditTargets
  FILE elf_auditTargets.cmake
  NAMESPACE elf_audit::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/elf_audit
)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/elf_auditConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/elf_auditConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/elf_audit
)

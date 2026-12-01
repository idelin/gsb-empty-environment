cmake_minimum_required(VERSION 3.16)
project(w02_2807a863b1 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Headless/sandboxed macOS hosts may expose /usr/bin/ar and /usr/bin/ranlib as
# xcode-select shims that fail without an active developer directory. Prefer
# the real CommandLineTools archiver when it is installed. On Linux this block
# is skipped and the normal toolchain archiver is used.
if(APPLE)
  find_program(GSB_CLT_AR NAMES ar
      PATHS /Library/Developer/CommandLineTools/usr/bin
      NO_DEFAULT_PATH)
  find_program(GSB_CLT_RANLIB NAMES ranlib
      PATHS /Library/Developer/CommandLineTools/usr/bin
      NO_DEFAULT_PATH)
  if(GSB_CLT_AR)
    set(CMAKE_AR "${GSB_CLT_AR}" CACHE FILEPATH "Static archiver" FORCE)
  endif()
  if(GSB_CLT_RANLIB)
    set(CMAKE_RANLIB "${GSB_CLT_RANLIB}" CACHE FILEPATH "Archive indexer" FORCE)
  endif()
endif()

# The library and every tool/test must build with the mandated zero-warning
# profile: -std=c++17 (from CMAKE_CXX_STANDARD + EXTENSIONS OFF) plus these.
add_compile_options(-Wall -Wextra -Wconversion -Werror)

add_library(gsb_elf_audit STATIC src/elf_audit.cpp)
target_include_directories(gsb_elf_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
set_target_properties(gsb_elf_audit PROPERTIES POSITION_INDEPENDENT_CODE ON)

enable_testing()

add_executable(test_elf_audit tests/test_elf_audit.cpp)
target_link_libraries(test_elf_audit PRIVATE gsb_elf_audit)
add_test(NAME elf_audit_unit COMMAND test_elf_audit)

add_executable(elf_audit_cli tools/elf_audit_cli.cpp)
target_link_libraries(elf_audit_cli PRIVATE gsb_elf_audit)
set_target_properties(elf_audit_cli PROPERTIES OUTPUT_NAME elf_audit)

add_executable(gen_elf_fixtures tools/gen_fixtures.cpp)
target_include_directories(gen_elf_fixtures PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)

# End-to-end CLI checks against generated synthetic ELF64 fixtures.
set(GSB_FIXTURE_DIR ${CMAKE_BINARY_DIR}/fixtures)
add_test(NAME elf_fixture_generation
    COMMAND gen_elf_fixtures ${GSB_FIXTURE_DIR})
set_tests_properties(elf_fixture_generation PROPERTIES FIXTURES_SETUP gsb_fixtures)

# Expected CLI exit codes: 0 ALLOW, 2 WARN, 1 DENY.
function(gsb_add_cli_case test_name fixture_file expected_exit)
  add_test(NAME ${test_name}
    COMMAND sh -c
            "\"$1\" \"$2\" >/dev/null 2>&1; actual=$?; echo \"cli exit=$actual expected=$3\"; test \"$actual\" = \"$3\""
            sh
            $<TARGET_FILE:elf_audit_cli>
            ${GSB_FIXTURE_DIR}/${fixture_file}
            ${expected_exit})
  set_tests_properties(${test_name} PROPERTIES FIXTURES_REQUIRED gsb_fixtures)
endfunction()

gsb_add_cli_case(cli_compliant_allows        compliant_full_relro_pie.elf 0)
gsb_add_cli_case(cli_rpath_hijack_blocked    rpath_hijack.elf            1)
gsb_add_cli_case(cli_partial_relro_warns     partial_relro.elf            2)
gsb_add_cli_case(cli_bad_interp_blocked      bad_interp.elf              1)
gsb_add_cli_case(cli_versym_oob_rejected    versym_oob.elf              1)
gsb_add_cli_case(cli_audit_module_blocked    audit_hijack.elf           1)
gsb_add_cli_case(cli_relro_coverage_warns    relro_coverage_gap.elf      2)

cmake_minimum_required(VERSION 3.16)
project(w30_639ff7a113 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Some sandboxed macOS images ship /usr/bin/ar as a broken xcrun shim. Prefer
# the real CommandLineTools archiver when it is present so the static library
# target can be produced without an interactive developer-tools install.
if(APPLE AND EXISTS /Library/Developer/CommandLineTools/usr/bin/ar)
  set(CMAKE_AR /Library/Developer/CommandLineTools/usr/bin/ar CACHE FILEPATH
      "Archiver used to build static libraries" FORCE)
endif()
if(APPLE AND EXISTS /Library/Developer/CommandLineTools/usr/bin/ranlib)
  set(CMAKE_RANLIB /Library/Developer/CommandLineTools/usr/bin/ranlib CACHE
      FILEPATH "Ranlib used to index static libraries" FORCE)
endif()

# Deterministic, warning-free build for both the embedded static library and
# the unit tests. The project intentionally has no third-party dependencies.
add_library(elfaudit STATIC
  src/elf_audit.cpp
)

target_include_directories(elfaudit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(elfaudit PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -pedantic
)

enable_testing()

add_executable(elf_audit_tests
  tests/elf_audit_tests.cpp
)

target_link_libraries(elf_audit_tests PRIVATE elfaudit)

target_compile_options(elf_audit_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -pedantic
)

add_test(NAME elf_audit_tests COMMAND elf_audit_tests)

cmake_minimum_required(VERSION 3.16)
project(macho_audit CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# In restricted sandboxes /usr/bin/ar may be an xcrun stub that cannot locate
# the developer directory. Prefer the real archiver from CommandLineTools when
# it exists, otherwise fall back to the PATH lookup.
find_program(REAL_AR
  NAMES ar
  PATHS /Library/Developer/CommandLineTools/usr/bin
  NO_DEFAULT_PATH
)
if(REAL_AR)
  set(CMAKE_AR "${REAL_AR}")
  set(CMAKE_CXX_ARCHIVE_CREATE
      "<CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>")
  set(CMAKE_CXX_ARCHIVE_FINISH "")
endif()

add_library(macho_audit STATIC
  src/macho_audit.cpp
  include/macho_audit/macho_audit.h
)
target_include_directories(macho_audit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(macho_audit PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

enable_testing()

add_executable(macho_audit_tests
  tests/test_audit.cpp
  tests/test_image_builder.cpp
  tests/test_image_builder.h
)
target_include_directories(macho_audit_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(macho_audit_tests PRIVATE macho_audit)
target_compile_options(macho_audit_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

add_test(NAME macho_audit_tests COMMAND macho_audit_tests)

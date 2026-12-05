cmake_minimum_required(VERSION 3.16)

if(APPLE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Apple CommandLineTools archiver" FORCE)
  endif()
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Apple CommandLineTools indexer" FORCE)
  endif()
endif()

project(nilfs2_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nilfs2_audit STATIC
  src/audit.cpp
)
target_include_directories(nilfs2_audit
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(nilfs2_audit PUBLIC cxx_std_17)

add_executable(nilfs2_audit_tests
  tests/audit_tests.cpp
)
target_link_libraries(nilfs2_audit_tests PRIVATE nilfs2_audit)
target_compile_features(nilfs2_audit_tests PRIVATE cxx_std_17)

if(MSVC)
  target_compile_options(nilfs2_audit PRIVATE /W4 /WX)
  target_compile_options(nilfs2_audit_tests PRIVATE /W4 /WX)
else()
  target_compile_options(nilfs2_audit PRIVATE
    -Wall -Wextra -Wpedantic -Werror
  )
  target_compile_options(nilfs2_audit_tests PRIVATE
    -Wall -Wextra -Wpedantic -Werror
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_test(NAME nilfs2_audit_tests COMMAND nilfs2_audit_tests)
endif()

cmake_minimum_required(VERSION 3.16)
project(pe_import_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The /usr/bin archiver on some macOS hosts is an xcrun shim and fails when
# no developer directory is selected. Prefer the standalone CLT tools when present.
if(APPLE)
  if(CMAKE_AR STREQUAL "/usr/bin/ar" AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
  endif()
  if(CMAKE_RANLIB STREQUAL "/usr/bin/ranlib" AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

add_library(pe_import_audit STATIC
  src/pe_import_audit.cpp
)
target_include_directories(pe_import_audit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

install(TARGETS pe_import_audit ARCHIVE DESTINATION lib)
install(DIRECTORY include/pe_import_audit DESTINATION include)

if(MSVC)
  target_compile_options(pe_import_audit PRIVATE /W4 /WX /permissive-)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(pe_import_audit PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(pe_import_audit_tests
    tests/pe_import_audit_tests.cpp
  )
  target_link_libraries(pe_import_audit_tests PRIVATE pe_import_audit)
  if(MSVC)
    target_compile_options(pe_import_audit_tests PRIVATE /W4 /WX /permissive-)
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pe_import_audit_tests PRIVATE
      -Wall -Wextra -Wconversion -Werror -pedantic
    )
  endif()
  add_test(NAME pe_import_audit_tests COMMAND pe_import_audit_tests)
endif()

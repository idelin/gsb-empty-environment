cmake_minimum_required(VERSION 3.16)
# In sandboxed macOS workspaces /usr/bin/ar and /usr/bin/ranlib can be the
# xcode-select shims, which fail when no active developer directory is set.
# Prefer the real Command Line Tools archiver when present. A caller-provided
# -DCMAKE_AR / -DCMAKE_RANLIB always wins.
if(NOT CMAKE_AR)
  foreach(_candidate_ar "/Library/Developer/CommandLineTools/usr/bin/ar"
                       "/opt/homebrew/bin/ar")
    if(EXISTS "${_candidate_ar}")
      set(CMAKE_AR "${_candidate_ar}" CACHE FILEPATH "Static archiver" FORCE)
      break()
    endif()
  endforeach()
endif()
if(NOT CMAKE_RANLIB)
  foreach(_candidate_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                            "/opt/homebrew/bin/ranlib")
    if(EXISTS "${_candidate_ranlib}")
      set(CMAKE_RANLIB "${_candidate_ranlib}" CACHE FILEPATH "Ranlib" FORCE)
      break()
    endif()
  endforeach()
endif()

project(apkguard_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(APKGUARD_BUILD_TESTS "Build apkguard unit tests" ON)
option(APKGUARD_BUILD_CLI "Build apk-audit command line tool" ON)

# Mandated strict warning set: clean build with
#   -std=c++17 -Wall -Wextra -Wconversion -Werror
set(APKGUARD_STRICT_FLAGS
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(apkguard STATIC
    src/zip.cpp
    src/signing.cpp
    src/audit.cpp
)
target_include_directories(apkguard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(apkguard PRIVATE ${APKGUARD_STRICT_FLAGS})
endif()

if(APKGUARD_BUILD_TESTS)
    enable_testing()
    add_executable(apkguard_tests
        tests/test_apk_guard.cpp
    )
    target_include_directories(apkguard_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(apkguard_tests PRIVATE apkguard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(apkguard_tests PRIVATE ${APKGUARD_STRICT_FLAGS})
    endif()
    add_test(NAME apkguard_unit_tests COMMAND apkguard_tests)
endif()

if(APKGUARD_BUILD_CLI)
    add_executable(apkguard_cli
        tools/apk_audit_cli.cpp
    )
    target_link_libraries(apkguard_cli PRIVATE apkguard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(apkguard_cli PRIVATE ${APKGUARD_STRICT_FLAGS})
    endif()
endif()

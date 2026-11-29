cmake_minimum_required(VERSION 3.16)
project(firmware_audit CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On headless macOS builders /usr/bin/ar can fail while locating the active
# CommandLineTools installation. Prefer the explicit tool when it is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
      CACHE FILEPATH "Archiver" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
      CACHE FILEPATH "Ranlib" FORCE)
endif()

add_library(firmware_audit STATIC
  src/firmware_audit.cpp
)
target_include_directories(firmware_audit
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(firmware_audit PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

include(CTest)
if(BUILD_TESTING)
  add_executable(firmware_audit_tests
    tests/test_firmware_audit.cpp
  )
  target_link_libraries(firmware_audit_tests PRIVATE firmware_audit)
  target_compile_options(firmware_audit_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
  add_test(NAME firmware_audit_tests COMMAND firmware_audit_tests)
endif()

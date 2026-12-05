cmake_minimum_required(VERSION 3.16)

if(APPLE)
  set(_IEC62351_APPLE_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_IEC62351_APPLE_CLT_BIN}/ar" AND NOT CMAKE_AR)
    set(CMAKE_AR "${_IEC62351_APPLE_CLT_BIN}/ar" CACHE FILEPATH "Static library archiver" FORCE)
    set(CMAKE_RANLIB "${_IEC62351_APPLE_CLT_BIN}/ranlib" CACHE FILEPATH "Static library ranlib" FORCE)
  endif()
endif()

project(iec62351_6_security_gateway CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(IEC62351_BUILD_TESTS "Build the IEC 62351-6 unit tests" ON)
option(IEC62351_BUILD_EXAMPLE "Build the embeddable gateway example" ON)

add_library(iec62351_6 STATIC
  src/ber.cpp
  src/crypto.cpp
  src/frame.cpp
  src/types.cpp
  src/guard.cpp
)

add_library(iec62351_6::iec62351_6 ALIAS iec62351_6)

target_include_directories(iec62351_6 PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_options(iec62351_6 PRIVATE
  -Wall
  -Wextra
  -Wpedantic
)

if(IEC62351_BUILD_TESTS)
  enable_testing()

  add_executable(iec62351_6_tests
    tests/test_iec62351_6.cpp
  )
  target_link_libraries(iec62351_6_tests PRIVATE iec62351_6)
  target_compile_options(iec62351_6_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
  )

  add_test(
    NAME iec62351_6_unit_tests
    COMMAND iec62351_6_tests
  )
endif()

if(IEC62351_BUILD_EXAMPLE)
  add_executable(iec62351_6_example examples/basic_usage.cpp)
  target_link_libraries(iec62351_6_example PRIVATE iec62351_6)
  target_compile_options(iec62351_6_example PRIVATE
    -Wall
    -Wextra
    -Wpedantic
  )
endif()

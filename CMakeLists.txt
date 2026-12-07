cmake_minimum_required(VERSION 3.16)
project(dukpt_aes_x924 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(DUKPT_AES_BUILD_TESTS "Build DUKPT-AES unit tests" ON)
option(DUKPT_AES_BUILD_EXAMPLES "Build DUKPT-AES examples" ON)

add_library(dukpt_aes STATIC
  src/bytes.cpp
  src/aes.cpp
  src/cmac.cpp
  src/dukpt.cpp
  src/auth.cpp
)

target_include_directories(dukpt_aes PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(dukpt_aes PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(DUKPT_AES_BUILD_TESTS)
  enable_testing()
  add_executable(dukpt_tests tests/dukpt_tests.cpp)
  target_link_libraries(dukpt_tests PRIVATE dukpt_aes)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(dukpt_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME dukpt_aes_unit_tests COMMAND dukpt_tests)
endif()

if(DUKPT_AES_BUILD_EXAMPLES)
  add_executable(dukpt_quickstart examples/quickstart.cpp)
  target_link_libraries(dukpt_quickstart PRIVATE dukpt_aes)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(dukpt_quickstart PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

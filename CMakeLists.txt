cmake_minimum_required(VERSION 3.16)
project(w07_4b3c5242f5 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
  set(S2_COMMAND_LINE_TOOLS_BIN "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${S2_COMMAND_LINE_TOOLS_BIN}/ar")
    set(CMAKE_AR "${S2_COMMAND_LINE_TOOLS_BIN}/ar")
    set(CMAKE_RANLIB "${S2_COMMAND_LINE_TOOLS_BIN}/ranlib")
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(s2_secure_frame STATIC
  src/error.cpp
  src/aes128.cpp
  src/ccm.cpp
  src/ctr_drbg.cpp
  src/security_level.cpp
  src/s2_extension.cpp
  src/s2_frame.cpp
  src/s2_session.cpp
)

target_include_directories(s2_secure_frame PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(s2_secure_frame PRIVATE
    -Wall
    -Wextra
    -Wpedantic
  )
endif()

enable_testing()

add_executable(s2_crypto_tests tests/test_crypto.cpp)
target_link_libraries(s2_crypto_tests PRIVATE s2_secure_frame)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(s2_crypto_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME s2_crypto_tests COMMAND s2_crypto_tests)

add_executable(s2_protocol_tests tests/test_protocol.cpp)
target_link_libraries(s2_protocol_tests PRIVATE s2_secure_frame)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(s2_protocol_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME s2_protocol_tests COMMAND s2_protocol_tests)

add_executable(s2_wrap_resync_tests tests/test_wrap_resync.cpp)
target_link_libraries(s2_wrap_resync_tests PRIVATE s2_secure_frame)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(s2_wrap_resync_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME s2_wrap_resync_tests COMMAND s2_wrap_resync_tests)

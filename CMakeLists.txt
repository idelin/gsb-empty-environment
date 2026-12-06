cmake_minimum_required(VERSION 3.16)
project(w07_709b575ea4 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GPON_SECURITY_BUILD_TESTS "Build GPON security engine unit tests" ON)
option(GPON_SECURITY_BUILD_DEMO "Build GPON security engine demo" ON)

add_library(gpon_security STATIC
  src/result.cpp
  src/secure.cpp
  src/aes.cpp
  src/counter.cpp
  src/superframe.cpp
  src/port_policy.cpp
  src/ploam.cpp
  src/key_manager.cpp
  src/gem_cipher.cpp
  src/security_engine.cpp
)
target_include_directories(gpon_security PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(gpon_security PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gpon_security PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(GPON_SECURITY_BUILD_DEMO)
  add_executable(gpon_security_demo examples/gpon_security_demo.cpp)
  target_link_libraries(gpon_security_demo PRIVATE gpon_security)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gpon_security_demo PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME gpon_security_demo COMMAND gpon_security_demo)
endif()

if(GPON_SECURITY_BUILD_TESTS)
  enable_testing()
  file(GLOB GPON_TEST_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.cpp
  )
  add_executable(gpon_security_tests
    tests/main.cpp
    ${GPON_TEST_SOURCES}
  )
  target_link_libraries(gpon_security_tests PRIVATE gpon_security)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gpon_security_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME gpon_security_tests COMMAND gpon_security_tests)
endif()

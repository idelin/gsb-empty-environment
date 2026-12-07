cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archive tool" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
endif()

project(w07_d3c558b7a0 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(eap_ikev2 STATIC
  src/common.cpp
  src/crypto.cpp
  src/x25519.cpp
  src/framing.cpp
  src/ike.cpp
  src/engine.cpp
)
target_include_directories(eap_ikev2 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(eap_ikev2 PRIVATE -Wall -Wextra -Wno-unused-parameter)

enable_testing()
add_executable(eap_ikev2_tests tests/test_engine.cpp)
target_link_libraries(eap_ikev2_tests PRIVATE eap_ikev2)
target_compile_options(eap_ikev2_tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME eap_ikev2_unit_tests COMMAND eap_ikev2_tests)

add_executable(eap_ikev2_demo examples/loopback_demo.cpp)
target_link_libraries(eap_ikev2_demo PRIVATE eap_ikev2)
target_compile_options(eap_ikev2_demo PRIVATE -Wall -Wextra -Wno-unused-parameter)

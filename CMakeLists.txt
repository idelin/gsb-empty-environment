cmake_minimum_required(VERSION 3.16)
if(APPLE)
  set(_ripv2_auth_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_ripv2_auth_clt_bin}/ar" AND EXISTS "${_ripv2_auth_clt_bin}/ranlib")
    set(CMAKE_AR "${_ripv2_auth_clt_bin}/ar" CACHE FILEPATH "Archive tool" FORCE)
    set(CMAKE_RANLIB "${_ripv2_auth_clt_bin}/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
  endif()
endif()

project(w07_de4fce42af CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_library(ripv2_auth STATIC
  src/sha256.cpp
  src/hmac_sha256.cpp
  src/peer_state.cpp
  src/key_ring.cpp
  src/ripv2_auth.cpp
)

target_include_directories(ripv2_auth PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_compile_features(ripv2_auth PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang|GNU)$")
  target_compile_options(ripv2_auth PRIVATE
    -Wall
    -Wextra
    -Wpedantic
  )
endif()

enable_testing()

add_executable(ripv2_auth_tests
  tests/test_ripv2_auth.cpp
)
target_link_libraries(ripv2_auth_tests PRIVATE ripv2_auth)

if(CMAKE_CXX_COMPILER_ID MATCHES "^(Clang|AppleClang|GNU)$")
  target_compile_options(ripv2_auth_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
  )
endif()

add_test(
  NAME ripv2_rfc4822_adversarial_tests
  COMMAND ripv2_auth_tests
)

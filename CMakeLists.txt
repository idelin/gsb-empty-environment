cmake_minimum_required(VERSION 3.16)

# In some macOS images / sandboxes /usr/bin/ar is an xcode-select shim that
# fails when no full Xcode is selected, even though the CommandLineTools
# toolchain is present. Prefer the CLT archiver explicitly on Apple hosts
# before project()/compiler tool discovery.
if(APPLE)
  set(_acme_clt_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(_acme_clt_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib")
  if(EXISTS "${_acme_clt_ar}")
    set(CMAKE_AR "${_acme_clt_ar}" CACHE FILEPATH "Static archiver" FORCE)
    set(CMAKE_AR "${_acme_clt_ar}")
  endif()
  if(EXISTS "${_acme_clt_ranlib}")
    set(CMAKE_RANLIB "${_acme_clt_ranlib}" CACHE FILEPATH "Static library indexer" FORCE)
    set(CMAKE_RANLIB "${_acme_clt_ranlib}")
  endif()
endif()

project(w05_ff17316c2d CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(acme_core STATIC
  src/error.cpp
  src/json.cpp
  src/codec.cpp
  src/state_machine.cpp
  src/nonce_pool.cpp
  src/jws.cpp
  src/account_store.cpp
  src/order_manager.cpp
  src/gateway.cpp
)
target_include_directories(acme_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(acme_core PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_executable(acme_tests
  tests/test_main.cpp
  tests/test_nonce.cpp
  tests/test_jws_header.cpp
  tests/test_keychange.cpp
  tests/test_orders.cpp
  tests/test_gateway.cpp
)
target_include_directories(acme_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(acme_tests PRIVATE acme_core)
target_compile_options(acme_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME acme_unit_tests COMMAND acme_tests)

add_executable(acme_example examples/basic_usage.cpp)
target_link_libraries(acme_example PRIVATE acme_core)
target_compile_options(acme_example PRIVATE -Wall -Wextra -Wpedantic)

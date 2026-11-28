cmake_minimum_required(VERSION 3.16)
project(srv6_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(GNUInstallDirs)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_library(srv6_core
  src/address.cpp
  src/packet.cpp
  src/sid.cpp
  src/router.cpp
  src/builder.cpp
  src/icmp.cpp
)

target_include_directories(srv6_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(srv6_core PUBLIC cxx_std_17)

target_compile_options(srv6_core PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

set_target_properties(srv6_core PROPERTIES
  POSITION_INDEPENDENT_CODE ON
)

add_library(srv6::srv6 ALIAS srv6_core)

install(TARGETS srv6_core
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

enable_testing()

add_executable(srv6_tests
  tests/test_main.cpp
  tests/test_address.cpp
  tests/test_packet.cpp
  tests/test_forwarding.cpp
  tests/test_encaps.cpp
  tests/test_usid.cpp
)

target_link_libraries(srv6_tests PRIVATE srv6_core)

target_compile_options(srv6_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

add_test(NAME srv6_tests COMMAND srv6_tests)

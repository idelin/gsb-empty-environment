cmake_minimum_required(VERSION 3.16)
project(ps_53711f4d23 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ppp_lcp STATIC
  src/framing.cpp
  src/packet.cpp
  src/negotiator.cpp
  src/machine.cpp
  src/endpoint.cpp
)
add_library(ppp_lcp::ppp_lcp ALIAS ppp_lcp)
target_include_directories(ppp_lcp PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_options(ppp_lcp PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(ppp_lcp_tests tests/test_ppp_lcp.cpp)
target_link_libraries(ppp_lcp_tests PRIVATE ppp_lcp)
target_compile_options(ppp_lcp_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME ppp_lcp_tests COMMAND ppp_lcp_tests)

cmake_minimum_required(VERSION 3.16)
project(ps_ce18824036 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

# Strict, zero-warning build as required by the task:
#   -std=c++17 -Wall -Wextra -Wconversion -Werror
set(PSBPF_STRICT_FLAGS -Wall -Wextra -Wconversion -Werror)

# Compiled core library. All map/ring/parsing logic is header-inline under
# include/psbpf; this translation unit provides the version symbol and the
# target carries the include path and pthread dependency for consumers.
add_library(psbpf_core STATIC
  src/psbpf.cpp
)
target_include_directories(psbpf_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_compile_features(psbpf_core PUBLIC cxx_std_17)
target_compile_options(psbpf_core PRIVATE ${PSBPF_STRICT_FLAGS})
target_link_libraries(psbpf_core PUBLIC Threads::Threads)
add_library(psbpf::psbpf ALIAS psbpf_core)

option(PSBPF_BUILD_TESTS "Build the psbpf test suites" ON)
option(PSBPF_BUILD_EXAMPLES "Build the psbpf demo" ON)

enable_testing()

function(psbpf_add_test executable source)
  add_executable(${executable} ${source})
  target_link_libraries(${executable} PRIVATE psbpf_core)
  target_compile_options(${executable} PRIVATE ${PSBPF_STRICT_FLAGS})
  add_test(NAME ${executable} COMMAND ${executable})
  set_tests_properties(${executable} PROPERTIES TIMEOUT 180)
endfunction()

if(PSBPF_BUILD_TESTS)
  psbpf_add_test(psbpf_smoke_test tests/smoke_test.cpp)
  psbpf_add_test(psbpf_lpm_test tests/lpm_test.cpp)
  psbpf_add_test(psbpf_policy_test tests/policy_test.cpp)
  psbpf_add_test(psbpf_ringbuf_test tests/ringbuf_test.cpp)
  psbpf_add_test(psbpf_ringbuf_mt_test tests/ringbuf_mt_test.cpp)
endif()

if(PSBPF_BUILD_EXAMPLES)
  add_executable(psbpf_example examples/demo.cpp)
  target_link_libraries(psbpf_example PRIVATE psbpf_core)
  target_compile_options(psbpf_example PRIVATE ${PSBPF_STRICT_FLAGS})
  add_test(NAME psbpf_example COMMAND psbpf_example)
  set_tests_properties(psbpf_example PROPERTIES TIMEOUT 30)
endif()

include(GNUInstallDirs)
install(TARGETS psbpf_core
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/psbpf DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

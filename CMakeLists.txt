cmake_minimum_required(VERSION 3.16)
project(ps_1579a39a7d CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(tcfq STATIC
  src/tcfq_scheduler.cpp
)
target_include_directories(tcfq PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(tcfq PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(tcfq PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

include(GNUInstallDirs)
install(TARGETS tcfq ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/tcfq DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

enable_testing()

function(add_tcfq_test target_name source_file)
  add_executable(${target_name} ${source_file})
  target_include_directories(${target_name} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
  )
  target_link_libraries(${target_name} PRIVATE tcfq)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME ${target_name} COMMAND ${target_name})
endfunction()

add_tcfq_test(test_flow_key tests/test_flow_key.cpp)
add_tcfq_test(test_horizon tests/test_horizon.cpp)
add_tcfq_test(test_new_flow_priority tests/test_new_flow_priority.cpp)
add_tcfq_test(test_drr_quantum tests/test_drr_quantum.cpp)
add_tcfq_test(test_pacing_precision tests/test_pacing_precision.cpp)
add_tcfq_test(test_throttle_lifecycle tests/test_throttle_lifecycle.cpp)

add_executable(tcfq_demo examples/fq_demo.cpp)
target_link_libraries(tcfq_demo PRIVATE tcfq)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(tcfq_demo PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()
add_test(NAME tcfq_demo_smoke COMMAND tcfq_demo)

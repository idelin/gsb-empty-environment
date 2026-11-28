cmake_minimum_required(VERSION 3.16)

project(landlock_sim VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LANDLOCK_SIM_WARNINGS
    -Wall
    -Wextra
    -Wconversion
    -Werror)

if(MSVC)
  set(LANDLOCK_SIM_WARNINGS /W4 /WX)
endif()

add_library(landlock_sim STATIC
  src/access.cpp
  src/audit.cpp
  src/rules.cpp
  src/tree.cpp)
add_library(landlock_sim::landlock_sim ALIAS landlock_sim)

target_include_directories(landlock_sim
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(landlock_sim PUBLIC cxx_std_17)
target_compile_options(landlock_sim PRIVATE ${LANDLOCK_SIM_WARNINGS})

include(CTest)
if(BUILD_TESTING)
  add_executable(landlock_sim_tests
    tests/test_landlock_sim.cpp)
  target_link_libraries(landlock_sim_tests PRIVATE landlock_sim)
  target_compile_options(landlock_sim_tests PRIVATE ${LANDLOCK_SIM_WARNINGS})
  add_test(NAME landlock_sim_tests COMMAND landlock_sim_tests)
endif()

install(TARGETS landlock_sim
  EXPORT landlock_sim_targets
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin)
install(DIRECTORY include/landlock_sim
  DESTINATION include)
install(EXPORT landlock_sim_targets
  NAMESPACE landlock_sim::
  DESTINATION lib/cmake/landlock_sim)

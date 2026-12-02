cmake_minimum_required(VERSION 3.16)
project(armv8m_sau_idau_verifier LANGUAGES CXX)

add_library(armv8m_sau src/armv8m_sau.cpp)
add_library(armv8m::sau ALIAS armv8m_sau)
target_include_directories(
  armv8m_sau
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(armv8m_sau PUBLIC cxx_std_17)

include(CTest)
if(BUILD_TESTING)
  add_executable(armv8m_sau_tests tests/test_armv8m_sau.cpp)
  target_link_libraries(armv8m_sau_tests PRIVATE armv8m_sau)
  target_compile_features(armv8m_sau_tests PRIVATE cxx_std_17)
  add_test(NAME armv8m_sau_tests COMMAND armv8m_sau_tests)
endif()

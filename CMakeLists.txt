cmake_minimum_required(VERSION 3.16)
project(ps_a39f564017 LANGUAGES CXX)

add_library(nvme_ana INTERFACE)
add_library(nvme_ana::nvme_ana ALIAS nvme_ana)
target_compile_features(nvme_ana INTERFACE cxx_std_17)
target_include_directories(
  nvme_ana
  INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

include(GNUInstallDirs)
install(TARGETS nvme_ana EXPORT nvme_anaTargets)
install(FILES include/nvme_ana.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
  EXPORT nvme_anaTargets
  NAMESPACE nvme_ana::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/nvme_ana)

include(CTest)
if(BUILD_TESTING)
  add_executable(nvme_ana_tests tests/test_nvme_ana.cpp)
  target_link_libraries(nvme_ana_tests PRIVATE nvme_ana)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
      nvme_ana_tests
      PRIVATE -std=c++17 -Wall -Wextra -Wconversion -Werror)
  endif()
  add_test(NAME nvme_ana_tests COMMAND nvme_ana_tests)
endif()

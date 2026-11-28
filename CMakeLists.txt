cmake_minimum_required(VERSION 3.16)
project(quic_rfc9002 LANGUAGES CXX)

add_library(quic_rfc9002 INTERFACE)
add_library(quic::rfc9002 ALIAS quic_rfc9002)
target_include_directories(
  quic_rfc9002
  INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(quic_rfc9002 INTERFACE cxx_std_17)

include(GNUInstallDirs)
install(TARGETS quic_rfc9002 EXPORT quic_rfc9002Targets)
install(DIRECTORY include/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
  EXPORT quic_rfc9002Targets
  NAMESPACE quic::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/quic_rfc9002)

include(CTest)
if(BUILD_TESTING)
  add_executable(rfc9002_loss_detection_test
                 tests/loss_detection_test.cpp)
  target_link_libraries(rfc9002_loss_detection_test PRIVATE quic_rfc9002)
  target_compile_options(
    rfc9002_loss_detection_test
    PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror)
  add_test(NAME rfc9002_loss_detection_test
           COMMAND rfc9002_loss_detection_test)
endif()

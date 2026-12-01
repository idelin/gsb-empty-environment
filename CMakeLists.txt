cmake_minimum_required(VERSION 3.16)
project(ps_6937c2bbe5 VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

add_library(raft STATIC src/raft.cpp)
add_library(raft::raft ALIAS raft)
target_compile_options(raft PRIVATE -Wall -Wextra -Wconversion -Werror)
target_include_directories(
  raft PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

add_executable(raft_tests tests/raft_tests.cpp)
target_link_libraries(raft_tests PRIVATE raft)
target_compile_options(raft_tests PRIVATE -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_test(NAME raft_tests COMMAND raft_tests)

include(CMakePackageConfigHelpers)
install(TARGETS raft EXPORT raftTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT raftTargets NAMESPACE raft::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/raft)
configure_package_config_file(
  cmake/raftConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/raftConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/raft)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/raftConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/raftConfig.cmake
              ${CMAKE_CURRENT_BINARY_DIR}/raftConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/raft)

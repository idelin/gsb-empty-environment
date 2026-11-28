cmake_minimum_required(VERSION 3.16)
project(vagg VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(vagg
  src/memory_pool.cpp
  src/data_chunk.cpp
  src/spill_store.cpp
  src/aggregation.cpp
)
add_library(vagg::vagg ALIAS vagg)
set_target_properties(vagg PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(vagg PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_options(vagg PRIVATE -Wall -Wextra -Wconversion -Werror)

include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

option(VAGG_BUILD_DEMO "Build the vagg demo executable" ON)
if(VAGG_BUILD_DEMO)
  add_executable(vagg_demo examples/demo.cpp)
  target_link_libraries(vagg_demo PRIVATE vagg)
  target_compile_options(vagg_demo PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

include(CMakePackageConfigHelpers)
install(TARGETS vagg EXPORT vaggTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/vagg DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT vaggTargets
  NAMESPACE vagg::
  FILE vaggTargets.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vagg
)
configure_package_config_file(
  cmake/vaggConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/vaggConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vagg
)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/vaggConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion
)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/vaggConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/vaggConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vagg
)

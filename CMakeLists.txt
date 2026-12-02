cmake_minimum_required(VERSION 3.16)
project(ps_c4ac5803e2 VERSION 1.0.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mvcc STATIC
  src/xid.cpp
  src/transaction.cpp
  src/visibility.cpp
  src/table.cpp
  src/vacuum.cpp
  src/engine.cpp
)

add_library(mvcc::mvcc ALIAS mvcc)

target_include_directories(mvcc PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>"
)

target_compile_features(mvcc PUBLIC cxx_std_17)
target_compile_options(mvcc PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

add_executable(mvcc_tests tests/mvcc_tests.cpp)
target_link_libraries(mvcc_tests PRIVATE mvcc)
target_compile_options(mvcc_tests PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

add_executable(mvcc_example examples/basic_usage.cpp)
target_link_libraries(mvcc_example PRIVATE mvcc)
target_compile_options(mvcc_example PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()
add_test(NAME mvcc_tests COMMAND mvcc_tests)

install(TARGETS mvcc
  EXPORT mvccTargets
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
install(DIRECTORY include/mvcc DESTINATION include)
install(EXPORT mvccTargets
  NAMESPACE mvcc::
  DESTINATION lib/cmake/mvcc
)

include(CMakePackageConfigHelpers)
configure_package_config_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mvccConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/mvccConfig.cmake"
  INSTALL_DESTINATION lib/cmake/mvcc
)
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/mvccConfigVersion.cmake"
  VERSION "${PROJECT_VERSION}"
  COMPATIBILITY SameMajorVersion
)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/mvccConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/mvccConfigVersion.cmake"
  DESTINATION lib/cmake/mvcc
)

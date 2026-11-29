cmake_minimum_required(VERSION 3.16)
project(ps_a46b6b9b84 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
find_package(Threads REQUIRED)
include(CMakePackageConfigHelpers)

add_library(write_thread src/write_thread.cpp)
add_library(write_thread::write_thread ALIAS write_thread)
target_include_directories(
  write_thread
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(write_thread PUBLIC cxx_std_17)
target_link_libraries(write_thread PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(
    write_thread PRIVATE -Wall -Wextra -Wconversion -Werror
  )
endif()

if(BUILD_TESTING)
  add_executable(write_thread_stress tests/write_thread_stress.cpp)
  target_link_libraries(write_thread_stress PRIVATE write_thread)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
      write_thread_stress PRIVATE -Wall -Wextra -Wconversion -Werror
    )
  endif()
  add_test(NAME write_thread_stress COMMAND write_thread_stress)
  set_tests_properties(write_thread_stress PROPERTIES TIMEOUT 120)
endif()

install(
  TARGETS write_thread
  EXPORT write_threadTargets
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
install(FILES include/write_thread.h DESTINATION include)

configure_package_config_file(
  cmake/write_threadConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/write_threadConfig.cmake"
  INSTALL_DESTINATION lib/cmake/write_thread
)
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/write_threadConfigVersion.cmake"
  VERSION 1.0.0
  COMPATIBILITY SameMajorVersion
)
install(
  FILES
    "${CMAKE_CURRENT_BINARY_DIR}/write_threadConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/write_threadConfigVersion.cmake"
  DESTINATION lib/cmake/write_thread
)
install(
  EXPORT write_threadTargets
  NAMESPACE write_thread::
  DESTINATION lib/cmake/write_thread
)

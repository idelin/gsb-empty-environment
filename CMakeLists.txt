cmake_minimum_required(VERSION 3.16)
project(w08_6cc6925b30 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(mar_detector STATIC
  src/mar_detector.cpp
)
target_include_directories(mar_detector PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(mar_detector PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(mar_detector PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
  )
endif()

add_executable(mar_detect_cli tools/mar_detect_cli.cpp)
target_link_libraries(mar_detect_cli PRIVATE mar_detector)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(mar_detect_cli PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
  )
endif()

enable_testing()
add_executable(mar_detector_tests tests/test_mar_detector.cpp)
target_link_libraries(mar_detector_tests PRIVATE mar_detector)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(mar_detector_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
  )
endif()

add_test(
  NAME mar_detector_unit_tests
  COMMAND mar_detector_tests
)

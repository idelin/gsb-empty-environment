cmake_minimum_required(VERSION 3.16)
# Keep the scaffold task identifier as the CMake project name; the embeddable
# library target is gsb_mpsc_ring (alias gsb::mpsc_ring).
project(w09_c9766ebaa0 VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_BUILD_TESTS "Build unit and stress tests" ON)
option(GSB_BUILD_BENCH "Build throughput benchmark" ON)
option(GSB_BUILD_EXAMPLES "Build usage examples" ON)
option(GSB_SANITIZE_ADDRESS "Build with AddressSanitizer" OFF)
option(GSB_SANITIZE_THREAD "Build with ThreadSanitizer" OFF)

if(GSB_SANITIZE_ADDRESS AND GSB_SANITIZE_THREAD)
  message(FATAL_ERROR "GSB_SANITIZE_ADDRESS and GSB_SANITIZE_THREAD are mutually exclusive")
endif()

# Header-only, pure C++17 standard-library interface target.
add_library(gsb_mpsc_ring INTERFACE)
add_library(gsb::mpsc_ring ALIAS gsb_mpsc_ring)
target_include_directories(
    gsb_mpsc_ring INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")
target_compile_features(gsb_mpsc_ring INTERFACE cxx_std_17)

if(GSB_SANITIZE_ADDRESS)
  message(STATUS "gsb: AddressSanitizer enabled")
  add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address)
endif()

if(GSB_SANITIZE_THREAD)
  message(STATUS "gsb: ThreadSanitizer enabled")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

find_package(Threads REQUIRED)

function(gsb_configure_target target_name)
  target_link_libraries(${target_name} PRIVATE gsb_mpsc_ring Threads::Threads)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wshadow -Wpedantic)
  endif()
endfunction()

enable_testing()

if(GSB_BUILD_TESTS)
  add_subdirectory(tests)
endif()

if(GSB_BUILD_BENCH)
  add_subdirectory(bench)
endif()

if(GSB_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()

install(TARGETS gsb_mpsc_ring EXPORT gsb_mpsc_ringTargets)
install(DIRECTORY include/gsb DESTINATION include)
install(EXPORT gsb_mpsc_ringTargets NAMESPACE gsb:: DESTINATION lib/cmake/gsb_mpsc_ring)

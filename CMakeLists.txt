cmake_minimum_required(VERSION 3.16)

# Some Apple command-line environments expose /usr/bin/ar and /usr/bin/ld as
# xcode-select shims without an active developer directory. Prefer the
# Command Line Tools binaries when they are present.
if(APPLE)
  set(FM_FUSED_APPLE_TOOLCHAIN /Library/Developer/CommandLineTools/usr/bin)
  if(EXISTS "${FM_FUSED_APPLE_TOOLCHAIN}/ar")
    set(CMAKE_AR "${FM_FUSED_APPLE_TOOLCHAIN}/ar" CACHE FILEPATH "Archive tool" FORCE)
    set(CMAKE_RANLIB "${FM_FUSED_APPLE_TOOLCHAIN}/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
  endif()
  if(EXISTS "${FM_FUSED_APPLE_TOOLCHAIN}/ld")
    set(CMAKE_LINKER "${FM_FUSED_APPLE_TOOLCHAIN}/ld" CACHE FILEPATH "Linker" FORCE)
  endif()
endif()

project(w11_cc9b827339 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(FM_FUSED_BUILD_TESTS "Build FM fused operator tests" ON)
option(FM_FUSED_BUILD_BENCH "Build FM fused benchmark" ON)
option(FM_FUSED_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(FM_FUSED_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer
                      -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(fm_fused STATIC
  src/fm_fused_c_api.cpp
)

target_include_directories(fm_fused PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(fm_fused PUBLIC cxx_std_20)
target_compile_options(fm_fused PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
)

if(FM_FUSED_BUILD_TESTS)
  enable_testing()
  add_executable(fm_fused_tests tests/test_fm_fused.cpp)
  target_link_libraries(fm_fused_tests PRIVATE fm_fused)
  target_compile_options(fm_fused_tests PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  )
  add_test(NAME fm_fused_correctness COMMAND fm_fused_tests)
endif()

if(FM_FUSED_BUILD_BENCH)
  add_executable(fm_bench bench/fm_bench.cpp)
  target_link_libraries(fm_bench PRIVATE fm_fused)
  target_compile_options(fm_bench PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  )
endif()

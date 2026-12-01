cmake_minimum_required(VERSION 3.16)
project(w01_74d2044b74 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(arm64_stage2_verifier
  src/stage2_verifier.cpp
)
target_include_directories(arm64_stage2_verifier
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(arm64_stage2_verifier
  PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

include(CTest)
if(BUILD_TESTING)
  add_executable(stage2_verifier_tests
    tests/test_stage2_verifier.cpp
  )
  target_link_libraries(stage2_verifier_tests PRIVATE arm64_stage2_verifier)
  target_compile_options(stage2_verifier_tests
    PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
  )
  add_test(NAME stage2_verifier_tests COMMAND stage2_verifier_tests)
endif()

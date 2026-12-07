cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR)
  find_program(SRMMU_CLANG_TOOL_AR
    NAMES ar
    HINTS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH
  )
  if(SRMMU_CLANG_TOOL_AR)
    get_filename_component(SRMMU_TOOL_DIRECTORY "${SRMMU_CLANG_TOOL_AR}" DIRECTORY)
    set(CMAKE_AR "${SRMMU_CLANG_TOOL_AR}" CACHE FILEPATH "Archive tool" FORCE)
    set(CMAKE_RANLIB "${SRMMU_TOOL_DIRECTORY}/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
  endif()
endif()

project(w08_d7dc866ec3 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(srmmu STATIC
  src/srmmu.cpp
)
target_include_directories(srmmu PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(srmmu PRIVATE
  -Wall -Wextra -Wpedantic
)

add_executable(srmmu_unit_tests
  tests/test_srmmu.cpp
)
target_link_libraries(srmmu_unit_tests PRIVATE srmmu)
target_compile_options(srmmu_unit_tests PRIVATE
  -Wall -Wextra -Wpedantic
)

enable_testing()
add_test(NAME srmmu_unit_tests COMMAND srmmu_unit_tests)

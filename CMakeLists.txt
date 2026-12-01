cmake_minimum_required(VERSION 3.16)

project(mte_tag_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mte_tag_engine STATIC src/mte_engine.cpp)
add_library(mte::tag_engine ALIAS mte_tag_engine)

target_include_directories(
  mte_tag_engine
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(mte_tag_engine PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(mte_tag_engine PRIVATE /W4 /WX /permissive-)
else()
  target_compile_options(mte_tag_engine PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

include(CTest)

if(BUILD_TESTING)
  add_executable(mte_engine_tests tests/mte_engine_tests.cpp)
  target_link_libraries(mte_engine_tests PRIVATE mte::tag_engine)

  if(MSVC)
    target_compile_options(mte_engine_tests PRIVATE /W4 /WX /permissive-)
  else()
    target_compile_options(mte_engine_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
  endif()

  add_test(NAME mte_engine_tests COMMAND mte_engine_tests)
endif()

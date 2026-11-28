cmake_minimum_required(VERSION 3.16)
project(arsc_guard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(arsc_guard STATIC
  src/arsc_guard.cpp
  include/arsc_guard/arsc_guard.h
)
add_library(arsc_guard::arsc_guard ALIAS arsc_guard)

target_include_directories(arsc_guard
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
  target_compile_options(arsc_guard PRIVATE /W4 /WX /utf-8)
else()
  target_compile_options(arsc_guard PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(arsc_guard_tests tests/arsc_guard_tests.cpp)
  target_link_libraries(arsc_guard_tests PRIVATE arsc_guard::arsc_guard)
  if(MSVC)
    target_compile_options(arsc_guard_tests PRIVATE /W4 /WX /utf-8)
  else()
    target_compile_options(arsc_guard_tests PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
  add_test(NAME arsc_guard_tests COMMAND arsc_guard_tests)
endif()

install(TARGETS arsc_guard
  EXPORT arsc_guardTargets
  ARCHIVE DESTINATION lib
)
install(FILES include/arsc_guard/arsc_guard.h
  DESTINATION include/arsc_guard
)
install(EXPORT arsc_guardTargets
  NAMESPACE arsc_guard::
  DESTINATION lib/cmake/arsc_guard
)

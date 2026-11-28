cmake_minimum_required(VERSION 3.16)

project(arm64_sve_sme_guard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sve_sme_guard STATIC
  src/sve_sme_guard.cpp
)
add_library(arm64::sve_sme_guard ALIAS sve_sme_guard)

target_include_directories(sve_sme_guard
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(sve_sme_guard PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(sve_sme_guard PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
elseif(MSVC)
  target_compile_options(sve_sme_guard PRIVATE /W4 /WX)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(sve_sme_guard_tests
    tests/test_sve_sme_guard.cpp
  )
  target_link_libraries(sve_sme_guard_tests PRIVATE arm64::sve_sme_guard)
  target_compile_features(sve_sme_guard_tests PRIVATE cxx_std_17)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(sve_sme_guard_tests PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  elseif(MSVC)
    target_compile_options(sve_sme_guard_tests PRIVATE /W4 /WX)
  endif()
  add_test(NAME sve_sme_guard_tests COMMAND sve_sme_guard_tests)
endif()

include(GNUInstallDirs)
install(TARGETS sve_sme_guard
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/arm64
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

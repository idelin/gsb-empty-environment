cmake_minimum_required(VERSION 3.16)
project(dex_static_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DEX_AUDIT_BUILD_TESTS "Build the dexaudit unit tests" ON)

add_library(dexaudit STATIC
  src/audit.cpp
  src/checksum.cpp
  src/leb128.cpp
)
add_library(dexaudit::dexaudit ALIAS dexaudit)

target_include_directories(dexaudit
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(dexaudit PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(dexaudit PRIVATE /W4 /WX)
else()
  target_compile_options(dexaudit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
endif()

if(DEX_AUDIT_BUILD_TESTS)
  enable_testing()
  add_executable(dexaudit_tests tests/test_dex_audit.cpp)
  target_link_libraries(dexaudit_tests PRIVATE dexaudit)
  if(MSVC)
    target_compile_options(dexaudit_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(dexaudit_tests PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
  add_test(NAME dexaudit_tests COMMAND dexaudit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS dexaudit
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

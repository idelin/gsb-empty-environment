cmake_minimum_required(VERSION 3.16)
project(ps_a7bdf457c5 CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(f2fs_engine STATIC src/engine.cpp)
target_include_directories(f2fs_engine PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

find_package(Threads REQUIRED)
target_link_libraries(f2fs_engine PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(f2fs_engine PRIVATE -Wall -Wextra -Wconversion -Werror)
elseif(MSVC)
  target_compile_options(f2fs_engine PRIVATE /W4 /WX)
endif()

option(F2FS_BUILD_TESTS "Build f2fs_engine unit tests" ON)
if(F2FS_BUILD_TESTS)
  add_executable(f2fs_engine_tests tests/test_engine.cpp)
  target_link_libraries(f2fs_engine_tests PRIVATE f2fs_engine)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(f2fs_engine_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
  elseif(MSVC)
    target_compile_options(f2fs_engine_tests PRIVATE /W4 /WX)
  endif()
  enable_testing()
  add_test(NAME f2fs_engine_tests COMMAND f2fs_engine_tests)
endif()

install(TARGETS f2fs_engine ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

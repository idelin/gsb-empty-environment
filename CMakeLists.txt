cmake_minimum_required(VERSION 3.16)

# 某些 macOS 环境仅安装了 Command Line Tools，而 /usr/bin 下的
# clang/ar/make 是依赖 xcode-select 的 shim（未激活开发者目录时会失败）。
# 未显式指定工具链时，直接回退到 CLT 自带的绝对路径工具。
if(APPLE)
  if(NOT CMAKE_CXX_COMPILER AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/clang++")
    set(CMAKE_CXX_COMPILER
        "/Library/Developer/CommandLineTools/usr/bin/clang++"
        CACHE FILEPATH "C++ compiler" FORCE)
  endif()
  if(NOT CMAKE_C_COMPILER AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/clang")
    set(CMAKE_C_COMPILER
        "/Library/Developer/CommandLineTools/usr/bin/clang"
        CACHE FILEPATH "C compiler" FORCE)
  endif()
  if(NOT CMAKE_MAKE_PROGRAM AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/make")
    set(CMAKE_MAKE_PROGRAM
        "/Library/Developer/CommandLineTools/usr/bin/make"
        CACHE FILEPATH "Make program" FORCE)
  endif()
endif()

project(avr32_security_engine CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(avr32sec STATIC
  src/avr32_engine.cpp
  src/c_api.cpp
)
target_include_directories(avr32sec PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(avr32sec PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(avr32_tests
  tests/test_avr32_engine.cpp
)
target_link_libraries(avr32_tests PRIVATE avr32sec)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(avr32_tests PRIVATE -Wall -Wextra)
endif()

add_executable(avr32_inspect
  tools/avr32_inspect.cpp
)
target_link_libraries(avr32_inspect PRIVATE avr32sec)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(avr32_inspect PRIVATE -Wall -Wextra)
endif()

enable_testing()
add_test(NAME avr32_unit_tests COMMAND avr32_tests)
add_test(NAME avr32_cli_demo COMMAND avr32_inspect --demo)

cmake_minimum_required(VERSION 3.16)

# 部分 macOS 环境（如无活动 Xcode 开发者目录的沙箱）中 /usr/bin/ar 是会失败的
# xcode-select 垫片；若 CommandLineTools 自带真实 ar/ranlib，则在 project() 前
# 固定使用它们，保证静态库归档在裸 cmake 流程下也可用。
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archive tool" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
endif()

project(w07_12023514de CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_YUBI_BUILD_TESTS "Build yubi_otp unit tests" ON)
option(GSB_YUBI_BUILD_TOOLS "Build ykotp command line tool" ON)
option(GSB_YUBI_BUILD_EXAMPLES "Build basic_verify example" ON)

# 核心嵌入式静态库：纯 C++17，无任何第三方依赖。
add_library(yubi_otp STATIC
  src/error.cpp
  src/modhex.cpp
  src/crc16.cpp
  src/aes128.cpp
  src/otp.cpp
  src/state_store.cpp
  src/verifier.cpp
)
set_target_properties(yubi_otp PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(yubi_otp PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(yubi_otp PRIVATE
  -Wall -Wextra -Wpedantic
)
# 旧版 GCC 的 std::filesystem 需要额外链接 stdc++fs；Apple Clang / 现代 GCC 不需要。
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
  target_link_libraries(yubi_otp PUBLIC stdc++fs)
endif()

if(GSB_YUBI_BUILD_TOOLS)
  add_executable(ykotp tools/ykotp.cpp)
  target_link_libraries(ykotp PRIVATE yubi_otp)
  target_compile_options(ykotp PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(GSB_YUBI_BUILD_EXAMPLES)
  add_executable(basic_verify examples/basic_verify.cpp)
  target_link_libraries(basic_verify PRIVATE yubi_otp)
  target_compile_options(basic_verify PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(GSB_YUBI_BUILD_TESTS)
  enable_testing()
  add_executable(yubi_otp_tests tests/test_yubi_otp.cpp)
  target_link_libraries(yubi_otp_tests PRIVATE yubi_otp)
  target_compile_options(yubi_otp_tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME yubi_otp_unit COMMAND yubi_otp_tests)
endif()

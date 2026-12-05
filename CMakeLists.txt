cmake_minimum_required(VERSION 3.16)
# 可移植性兜底：在部分 macOS 沙箱镜像中，/usr/bin/ar 与 /usr/bin/ranlib 是
# 依赖 xcode-select 的占位 shim（未配置开发者目录时归档步骤直接失败），而真正
# 的工具位于 CommandLineTools/usr/bin（与 PATH 中的 clang 包装器同源）。
# 在 project() 探测 binutils 之前把 CMAKE_AR/CMAKE_RANLIB 预置为真实工具；
# 其他平台或正常 Xcode/CLT 环境不受影响。
if(APPLE)
  set(_vdex_preferred_ar "")
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_vdex_preferred_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
  elseif(EXISTS "/opt/homebrew/bin/ar")
    set(_vdex_preferred_ar "/opt/homebrew/bin/ar")
  endif()
  if(_vdex_preferred_ar AND
      ("${CMAKE_AR}" STREQUAL "" OR CMAKE_AR STREQUAL "/usr/bin/ar"))
    set(CMAKE_AR "${_vdex_preferred_ar}" CACHE FILEPATH "Archiver" FORCE)
    get_filename_component(_vdex_ar_dir "${_vdex_preferred_ar}" DIRECTORY)
    if(EXISTS "${_vdex_ar_dir}/ranlib" AND
        ("${CMAKE_RANLIB}" STREQUAL "" OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
      set(CMAKE_RANLIB "${_vdex_ar_dir}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

project(w06_5e810b3152 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# 可嵌入静态库：仅依赖 C++17 标准库。
add_library(vdex_audit STATIC
  src/vdex_audit.cpp
)
target_include_directories(vdex_audit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(vdex_audit PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(vdex_audit PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

# 命令行审计前端（宿主集成示例）。
add_executable(vdex_audit_cli tools/vdex_audit_cli.cpp)
target_link_libraries(vdex_audit_cli PRIVATE vdex_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(vdex_audit_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()

# 单元测试（自带最小框架，无外部依赖）。
add_executable(vdex_audit_tests tests/test_vdex_audit.cpp)
target_link_libraries(vdex_audit_tests PRIVATE vdex_audit)
target_compile_definitions(vdex_audit_tests PRIVATE
  VDEX_TEST_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(vdex_audit_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME vdex_audit_unit_tests
  COMMAND vdex_audit_tests
  WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)
add_test(NAME vdex_audit_cli_help
  COMMAND vdex_audit_cli --help
)

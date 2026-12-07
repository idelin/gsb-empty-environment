cmake_minimum_required(VERSION 3.16)

# 部分 macOS 沙箱中 /usr/bin/ar、/usr/bin/ranlib 是依赖 xcode-select 的
# 垫片，在无 GUI/未激活开发者目录时会失败。若 CommandLineTools 自带真实
# 归档工具则直接使用；其他平台/正常环境不受影响。
if(APPLE AND NOT CMAKE_AR)
    set(_DEVAPC_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_DEVAPC_CLT_BIN}/ar")
        set(CMAKE_AR "${_DEVAPC_CLT_BIN}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_DEVAPC_CLT_BIN}/ranlib")
        set(CMAKE_RANLIB "${_DEVAPC_CLT_BIN}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
    unset(_DEVAPC_CLT_BIN)
endif()

project(devapc_model LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# 隔离库：仅依赖 C++17 标准库，PUBLIC 暴露 include/
add_library(devapc STATIC src/devapc.cpp)
target_include_directories(devapc PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(devapc PRIVATE -Wall -Wextra -Wpedantic)

# 零第三方依赖单元测试（自带断言框架）
enable_testing()
add_executable(devapc_tests tests/test_devapc.cpp)
target_link_libraries(devapc_tests PRIVATE devapc)
target_compile_options(devapc_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME devapc_tests COMMAND devapc_tests)

# 接入示例
add_executable(devapc_demo examples/demo.cpp)
target_link_libraries(devapc_demo PRIVATE devapc)
target_compile_options(devapc_demo PRIVATE -Wall -Wextra -Wpedantic)

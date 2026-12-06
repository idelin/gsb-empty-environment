cmake_minimum_required(VERSION 3.16)
project(w07_a2afb43b45 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 部分 macOS 精简环境中 /usr/bin/ar 是依赖 xcode-select 的垫片, 在未设置
# 活跃开发者目录时会直接失败; 若 CommandLineTools 自带真实 ar/ranlib 则
# 显式选用, 保证静态库归档步骤可用 (其他平台不受影响)。
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static library archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static library indexer" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# 纯 C++17、零外部依赖的 Hawk 服务端认证静态库。
add_library(hawk_auth STATIC
    src/hawk_auth.cpp
)
target_include_directories(hawk_auth PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(hawk_auth PRIVATE
    -Wall -Wextra -Wpedantic
)

# 单元测试可执行文件 (自带极简断言框架, 不依赖第三方测试库)。
add_executable(hawk_tests
    tests/test_hawk_auth.cpp
)
target_link_libraries(hawk_tests PRIVATE hawk_auth)
target_compile_options(hawk_tests PRIVATE
    -Wall -Wextra -Wpedantic
)

enable_testing()
add_test(NAME hawk_unit_tests COMMAND hawk_tests)

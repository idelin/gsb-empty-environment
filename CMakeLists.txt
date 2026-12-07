cmake_minimum_required(VERSION 3.16)

# 部分 macOS 环境下 /usr/bin/ar 是依赖 xcode-select 的占位 shim（开发者目录
# 未正确指向时会直接失败）。在启用语言前把归档工具固定到 CommandLineTools
# 自带的 ar/ranlib；其他平台或标准环境不受影响。
if(APPLE)
    set(_seos_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_seos_clt_bin}/ar")
        set(CMAKE_AR "${_seos_clt_bin}/ar" CACHE FILEPATH "Static library archiver" FORCE)
        if(EXISTS "${_seos_clt_bin}/ranlib")
            set(CMAKE_RANLIB "${_seos_clt_bin}/ranlib" CACHE FILEPATH "Static library ranlib" FORCE)
        endif()
    endif()
endif()

project(hid_seos LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(seos STATIC
    src/core.cpp
    src/aes.cpp
    src/keys.cpp
    src/handshake.cpp
    src/channel.cpp
    src/endpoint.cpp
)

target_include_directories(seos PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(seos PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()

add_executable(seos_tests
    tests/test_main.cpp
    tests/test_aes.cpp
    tests/test_keys.cpp
    tests/test_handshake.cpp
    tests/test_channel.cpp
    tests/test_state_machine.cpp
)

target_link_libraries(seos_tests PRIVATE seos)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(seos_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_test(NAME seos_unit_tests COMMAND seos_tests)

add_executable(seos_demo examples/demo_e2e.cpp)
target_link_libraries(seos_demo PRIVATE seos)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(seos_demo PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

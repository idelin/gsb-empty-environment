cmake_minimum_required(VERSION 3.16)

# 部分 macOS 仿真环境中 /usr/bin/ar 与 /usr/bin/ranlib 是依赖
# xcode-select 活动开发者目录的垫片；当该目录未配置时归档步骤会失败。
# CommandLineTools 自带的真实工具始终可用，因此在 project() 之前预置。
# 若调用方通过 -DCMAKE_AR/-DCMAKE_RANLIB 显式指定，则尊重调用方选择。
if(APPLE AND NOT CMAKE_AR)
    set(_vtl_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_vtl_clt_bin}/ar")
        set(CMAKE_AR "${_vtl_clt_bin}/ar" CACHE FILEPATH
            "Archiver for static libraries" FORCE)
        if(EXISTS "${_vtl_clt_bin}/ranlib")
            set(CMAKE_RANLIB "${_vtl_clt_bin}/ranlib" CACHE FILEPATH
                "Ranlib for static libraries" FORCE)
        endif()
    endif()
endif()

project(vtl_isolation VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(vtl_isolation STATIC
    src/sha256.cpp
    src/memory_core.cpp
)
target_include_directories(vtl_isolation PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(MSVC)
    target_compile_options(vtl_isolation PRIVATE /W4 /permissive-)
else()
    target_compile_options(vtl_isolation PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(vtl_tests
    tests/main.cpp
    tests/test_permissions.cpp
    tests/test_hvci.cpp
    tests/test_large_page.cpp
    tests/test_vtl_call.cpp
)
target_link_libraries(vtl_tests PRIVATE vtl_isolation)
if(MSVC)
    target_compile_options(vtl_tests PRIVATE /W4 /permissive-)
else()
    target_compile_options(vtl_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vtl_unit_tests COMMAND vtl_tests)

add_executable(vtl_demo examples/demo.cpp)
target_link_libraries(vtl_demo PRIVATE vtl_isolation)
if(MSVC)
    target_compile_options(vtl_demo PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vtl_demo_smoke COMMAND vtl_demo)

include(GNUInstallDirs)
install(TARGETS vtl_isolation ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(TARGETS vtl_tests vtl_demo RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/vtl DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

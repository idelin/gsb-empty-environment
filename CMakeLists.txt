cmake_minimum_required(VERSION 3.16)
project(ps_31e66affb7 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(exfat
    src/allocator.cpp
    src/bitmap.cpp
    src/checksum.cpp
    src/common.cpp
    src/device.cpp
    src/directory.cpp
    src/fat.cpp
    src/upcase.cpp
    src/volume.cpp
)

target_include_directories(exfat PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(MSVC)
    target_compile_options(exfat PRIVATE /W4 /WX)
else()
    target_compile_options(exfat PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

enable_testing()

add_executable(exfat_tests tests/test_main.cpp)
target_link_libraries(exfat_tests PRIVATE exfat)
if(MSVC)
    target_compile_options(exfat_tests PRIVATE /W4 /WX)
else()
    target_compile_options(exfat_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

add_test(NAME exfat_tests COMMAND exfat_tests)

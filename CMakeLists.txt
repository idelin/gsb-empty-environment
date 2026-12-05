cmake_minimum_required(VERSION 3.16)
project(isorr LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(isorr
    src/block_device.cpp
    src/susp.cpp
    src/reader.cpp
    src/image.cpp
    src/writer.cpp)
target_include_directories(isorr PUBLIC include PRIVATE src)
target_compile_options(isorr PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic)

enable_testing()

add_executable(test_roundtrip tests/test_roundtrip.cpp)
target_link_libraries(test_roundtrip PRIVATE isorr)
target_include_directories(test_roundtrip PRIVATE src)
target_compile_options(test_roundtrip PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic)
add_test(NAME roundtrip COMMAND test_roundtrip)

add_executable(test_negative tests/test_negative.cpp)
target_link_libraries(test_negative PRIVATE isorr)
target_include_directories(test_negative PRIVATE src)
target_compile_options(test_negative PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic)
add_test(NAME negative COMMAND test_negative)

add_executable(test_sector_boundary tests/test_sector_boundary.cpp)
target_link_libraries(test_sector_boundary PRIVATE isorr)
target_include_directories(test_sector_boundary PRIVATE src)
target_compile_options(test_sector_boundary PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic)
add_test(NAME sector_boundary COMMAND test_sector_boundary)

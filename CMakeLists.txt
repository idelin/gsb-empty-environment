cmake_minimum_required(VERSION 3.16)
project(ps_8d5c444211 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ptp_bmca STATIC
  src/dataset_comparison.cpp
  src/bmca.cpp
)
target_include_directories(ptp_bmca PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(ptp_bmca PRIVATE -Wall -Wextra -Wconversion -Werror)

enable_testing()

add_executable(ptp_bmca_tests tests/test_main.cpp)
target_link_libraries(ptp_bmca_tests PRIVATE ptp_bmca)
target_compile_options(ptp_bmca_tests PRIVATE -Wall -Wextra -Wconversion -Werror)

add_test(NAME ptp_bmca_tests COMMAND ptp_bmca_tests)

cmake_minimum_required(VERSION 3.16)
project(w30_aea65782d0 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CAPAUDIT_SOURCES
    src/capabilities.cpp
    src/credentials.cpp
    src/execve.cpp
    src/reachability.cpp
    src/vfs_caps.cpp
)

add_library(capaudit OBJECT ${CAPAUDIT_SOURCES})
target_include_directories(capaudit PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(capaudit PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_executable(capaudit_test tests/capaudit_test.cpp)
target_link_libraries(capaudit_test PRIVATE capaudit)
target_compile_options(capaudit_test PRIVATE
    -Wall -Wextra -Wconversion -Werror
)
add_test(NAME capaudit_test COMMAND capaudit_test)

add_executable(policy_demo examples/policy_demo.cpp)
target_link_libraries(policy_demo PRIVATE capaudit)
target_compile_options(policy_demo PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

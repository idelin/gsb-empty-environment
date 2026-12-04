cmake_minimum_required(VERSION 3.16)
project(w05_114f8f89fd CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(scion_epic
    src/crypto.cpp
    src/packet.cpp
    src/verify.cpp
)
add_library(SCION::EPIC ALIAS scion_epic)
target_include_directories(scion_epic PUBLIC include)
target_compile_features(scion_epic PUBLIC cxx_std_17)

if (MSVC)
    target_compile_options(scion_epic PRIVATE /W4)
else()
    target_compile_options(scion_epic PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_executable(scion_epic_tests tests/test_scion_epic.cpp)
target_link_libraries(scion_epic_tests PRIVATE scion_epic)
target_compile_features(scion_epic_tests PRIVATE cxx_std_17)
add_test(NAME scion_epic_tests COMMAND scion_epic_tests)

cmake_minimum_required(VERSION 3.16)
project(vbtree_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(vbtree
    src/page.cpp
    src/overflow.cpp
    src/leaf.cpp
)

target_include_directories(vbtree
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(vbtree PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(vbtree PRIVATE /W4)
else()
    target_compile_options(vbtree PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS vbtree
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/vbtree
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

enable_testing()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_main.cpp")
    add_executable(vbtree_tests tests/test_main.cpp)
    target_link_libraries(vbtree_tests PRIVATE vbtree)
    add_test(NAME vbtree_tests COMMAND vbtree_tests)
endif()

cmake_minimum_required(VERSION 3.16)
project(elf_guard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(elf_guard STATIC src/elf_guard.cpp)
add_library(elf_guard::elf_guard ALIAS elf_guard)
target_include_directories(elf_guard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_options(elf_guard PRIVATE -Wall -Wextra -Wconversion -Werror)

include(CTest)
if(BUILD_TESTING)
    add_executable(elf_guard_tests tests/test_elf_guard.cpp)
    target_link_libraries(elf_guard_tests PRIVATE elf_guard)
    target_compile_options(elf_guard_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror)
    add_test(NAME elf_guard_tests COMMAND elf_guard_tests)
endif()

include(GNUInstallDirs)
install(TARGETS elf_guard
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(FILES include/elf_guard.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

cmake_minimum_required(VERSION 3.16)
project(ps_3f0a04b251 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ART_ENABLE_ASAN "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(ART_ENABLE_TSAN "Build with ThreadSanitizer" OFF)

if(ART_ENABLE_ASAN AND ART_ENABLE_TSAN)
    message(FATAL_ERROR "ART_ENABLE_ASAN and ART_ENABLE_TSAN are mutually exclusive")
endif()

if(ART_ENABLE_ASAN)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=address,undefined -fno-omit-frame-pointer")
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=address,undefined")
endif()

if(ART_ENABLE_TSAN)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=thread -fno-omit-frame-pointer")
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=thread")
endif()

find_package(Threads REQUIRED)

add_library(art STATIC
    src/adaptive_radix_tree.cpp
)
target_include_directories(art PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(art PRIVATE
    -Wall -Wextra -Wconversion -Werror
)
target_link_libraries(art PUBLIC Threads::Threads)

include(GNUInstallDirs)
install(TARGETS art
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/art
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

enable_testing()

add_executable(art_unit_tests
    tests/art_unit_tests.cpp
)
target_link_libraries(art_unit_tests PRIVATE art)
target_compile_options(art_unit_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror
)
add_test(NAME art_unit_tests COMMAND art_unit_tests)

add_executable(art_stress_tests
    tests/art_stress_tests.cpp
)
target_link_libraries(art_stress_tests PRIVATE art)
target_compile_options(art_stress_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror
)
add_test(NAME art_stress_tests COMMAND art_stress_tests)
set_tests_properties(art_stress_tests PROPERTIES TIMEOUT 180)

add_executable(art_demo
    examples/basic_demo.cpp
)
target_link_libraries(art_demo PRIVATE art)
target_compile_options(art_demo PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

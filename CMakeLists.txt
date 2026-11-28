cmake_minimum_required(VERSION 3.16)
project(classguard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(classguard STATIC src/class_file_validator.cpp)
add_library(classguard::classguard ALIAS classguard)

target_include_directories(
    classguard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(classguard PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(classguard PRIVATE -Wall -Wextra -Wconversion -Werror)
elseif(MSVC)
    target_compile_options(classguard PRIVATE /W4 /WX /utf-8)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(classguard_tests tests/test_class_file_validator.cpp)
    target_link_libraries(classguard_tests PRIVATE classguard::classguard)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(classguard_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
    elseif(MSVC)
        target_compile_options(classguard_tests PRIVATE /W4 /WX /utf-8)
    endif()
    add_test(NAME classguard_tests COMMAND classguard_tests)
endif()

include(GNUInstallDirs)
install(TARGETS classguard ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

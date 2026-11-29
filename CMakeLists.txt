cmake_minimum_required(VERSION 3.16)

project(landlock_verify VERSION 1.0.0 LANGUAGES CXX)

add_library(landlock_verify INTERFACE)
add_library(landlock_verify::landlock_verify ALIAS landlock_verify)

target_compile_features(landlock_verify INTERFACE cxx_std_17)
target_include_directories(
    landlock_verify
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

include(CTest)

if(BUILD_TESTING)
    add_executable(landlock_verify_test tests/landlock_verify_test.cpp)
    target_link_libraries(landlock_verify_test PRIVATE landlock_verify::landlock_verify)
    set_target_properties(landlock_verify_test PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(
        landlock_verify_test
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
    add_test(NAME landlock_verify_test COMMAND landlock_verify_test)
endif()

include(GNUInstallDirs)

install(TARGETS landlock_verify EXPORT landlock_verifyTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT landlock_verifyTargets
    FILE landlock_verifyTargets.cmake
    NAMESPACE landlock_verify::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/landlock_verify)

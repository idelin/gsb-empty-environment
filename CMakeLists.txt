cmake_minimum_required(VERSION 3.16)
project(uringcore VERSION 1.0.0 LANGUAGES CXX)

add_library(uringcore STATIC src/ring.cpp)
add_library(uringcore::uringcore ALIAS uringcore)

target_compile_features(uringcore PUBLIC cxx_std_17)
set_target_properties(uringcore PROPERTIES
    CXX_EXTENSIONS OFF
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES)
target_include_directories(uringcore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

if(MSVC)
    target_compile_options(uringcore PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(uringcore PRIVATE
        -Wall -Wextra -Wconversion -Werror)
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(uringcore_tests tests/ring_tests.cpp)
    target_link_libraries(uringcore_tests PRIVATE uringcore::uringcore)
    if(MSVC)
        target_compile_options(uringcore_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(uringcore_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror)
    endif()
    add_test(NAME uringcore_tests COMMAND uringcore_tests)
endif()

include(GNUInstallDirs)
install(TARGETS uringcore
    EXPORT uringcoreTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT uringcoreTargets
    NAMESPACE uringcore::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/uringcore)

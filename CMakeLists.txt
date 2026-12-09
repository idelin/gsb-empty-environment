cmake_minimum_required(VERSION 3.16)
project(online_regression LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(online_regression INTERFACE)
add_library(online_regression::online_regression ALIAS online_regression)
target_include_directories(
    online_regression
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(online_regression INTERFACE cxx_std_17)

include(CTest)
if(BUILD_TESTING)
    add_executable(online_regression_tests
                   tests/online_regression_tests.cpp)
    target_link_libraries(online_regression_tests PRIVATE online_regression)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(online_regression_tests PRIVATE
                               -O2 -Wall -Wextra -pedantic)
    elseif(MSVC)
        target_compile_options(online_regression_tests PRIVATE /O2 /W4)
    endif()
    add_test(NAME online_regression_tests
             COMMAND online_regression_tests)
endif()

include(GNUInstallDirs)
install(TARGETS online_regression
        EXPORT online_regressionTargets)
install(FILES include/online_regression.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT online_regressionTargets
        NAMESPACE online_regression::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/online_regression)

cmake_minimum_required(VERSION 3.16)

project(bfq_scheduler VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)

option(BFQ_BUILD_TESTS "Build the deterministic BFQ scheduler tests" ON)

add_library(bfq_scheduler INTERFACE)
add_library(bfq::bfq_scheduler ALIAS bfq_scheduler)

target_compile_features(bfq_scheduler INTERFACE cxx_std_17)
target_include_directories(
    bfq_scheduler
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

if(MSVC)
    target_compile_options(bfq_scheduler INTERFACE /W4 /WX)
else()
    target_compile_options(
        bfq_scheduler
        INTERFACE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
endif()

include(CTest)

if(BUILD_TESTING AND BFQ_BUILD_TESTS)
    add_executable(
        bfq_scheduler_tests
        tests/test_bfq_scheduler.cpp)
    target_link_libraries(
        bfq_scheduler_tests
        PRIVATE
            bfq::bfq_scheduler)
    add_test(NAME bfq_scheduler_tests COMMAND bfq_scheduler_tests)
endif()

install(
    TARGETS bfq_scheduler
    EXPORT bfq_schedulerTargets)
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT bfq_schedulerTargets
    NAMESPACE bfq::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/bfq_scheduler)

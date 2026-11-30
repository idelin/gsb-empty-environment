cmake_minimum_required(VERSION 3.16)
project(radix_kv_cache LANGUAGES CXX)

add_library(radix_kv_cache INTERFACE)
add_library(radix_kv_cache::radix_kv_cache ALIAS radix_kv_cache)

target_compile_features(radix_kv_cache INTERFACE cxx_std_17)
target_include_directories(
    radix_kv_cache
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

option(RADIX_KV_CACHE_BUILD_TESTS "Build the radix KV cache unit tests" ON)

include(GNUInstallDirs)
install(TARGETS radix_kv_cache EXPORT radix_kv_cacheTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT radix_kv_cacheTargets
    NAMESPACE radix_kv_cache::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/radix_kv_cache)

if(RADIX_KV_CACHE_BUILD_TESTS)
    enable_testing()

    add_executable(radix_kv_cache_tests tests/radix_kv_cache_tests.cpp)
    target_link_libraries(
        radix_kv_cache_tests PRIVATE radix_kv_cache::radix_kv_cache)

    if(MSVC)
        target_compile_options(
            radix_kv_cache_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(
            radix_kv_cache_tests PRIVATE
                -Wall -Wextra -Wconversion -Werror)
    endif()

    add_test(NAME radix_kv_cache_tests COMMAND radix_kv_cache_tests)
endif()

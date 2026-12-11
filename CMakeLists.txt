cmake_minimum_required(VERSION 3.16)
project(poset_cover LANGUAGES CXX)

add_library(poset_cover INTERFACE)
add_library(poset_cover::poset_cover ALIAS poset_cover)

target_include_directories(poset_cover INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(poset_cover INTERFACE cxx_std_20)

include(GNUInstallDirs)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS poset_cover EXPORT poset_coverTargets)
install(EXPORT poset_coverTargets
    NAMESPACE poset_cover::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/poset_cover
)

option(POSET_COVER_BUILD_TESTS "Build poset_cover tests and benchmarks" ON)

enable_testing()

if(POSET_COVER_BUILD_TESTS)
    add_executable(poset_cover_tests tests/poset_cover_tests.cpp)
    target_link_libraries(poset_cover_tests PRIVATE poset_cover)
    target_compile_options(poset_cover_tests PRIVATE
        $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic>
    )
    add_test(NAME poset_cover_tests COMMAND poset_cover_tests)
endif()

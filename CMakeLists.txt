cmake_minimum_required(VERSION 3.16)

project(mpls_rsvp_te
    VERSION 1.0.0
    DESCRIPTION "Zero-dependency MPLS RSVP-TE bandwidth, preemption and FRR library"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mpls_rsvp_te INTERFACE)
add_library(mpls::rsvp_te ALIAS mpls_rsvp_te)
target_include_directories(mpls_rsvp_te
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(mpls_rsvp_te INTERFACE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(mpls_rsvp_te
        INTERFACE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
elseif(MSVC)
    target_compile_options(mpls_rsvp_te INTERFACE /W4 /WX)
endif()

enable_testing()

add_executable(rsvp_te_tests tests/rsvp_te_tests.cpp)
target_link_libraries(rsvp_te_tests PRIVATE mpls::rsvp_te)
add_test(NAME rsvp_te_tests COMMAND rsvp_te_tests)

add_executable(rsvp_te_demo examples/demo.cpp)
target_link_libraries(rsvp_te_demo PRIVATE mpls::rsvp_te)

install(TARGETS mpls_rsvp_te EXPORT mpls_rsvp_te_targets)
install(DIRECTORY include/ DESTINATION include)
install(EXPORT mpls_rsvp_te_targets
    FILE mpls_rsvp_teConfig.cmake
    NAMESPACE mpls::
    DESTINATION lib/cmake/mpls_rsvp_te)

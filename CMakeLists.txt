cmake_minimum_required(VERSION 3.16)

project(vtd_static_verify LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)

add_library(vtd_static_verify src/vtd_static_verify.cpp)
add_library(vtd::static_verify ALIAS vtd_static_verify)

target_compile_features(vtd_static_verify PUBLIC cxx_std_17)
target_include_directories(
    vtd_static_verify
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

set(VTD_STRICT_WARNINGS "")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(VTD_STRICT_WARNINGS
        -Wall
        -Wextra
        -Wconversion
        -Werror)
endif()
target_compile_options(vtd_static_verify PRIVATE ${VTD_STRICT_WARNINGS})

include(GNUInstallDirs)
install(TARGETS vtd_static_verify
        EXPORT vtd_static_verify_targets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT vtd_static_verify_targets
        NAMESPACE vtd::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vtd_static_verify)

include(CTest)
if(BUILD_TESTING)
    add_executable(vtd_static_verify_tests tests/vtd_static_verify_tests.cpp)
    target_link_libraries(vtd_static_verify_tests PRIVATE vtd_static_verify)
    target_compile_options(vtd_static_verify_tests
                           PRIVATE ${VTD_STRICT_WARNINGS})
    add_test(NAME vtd_static_verify_tests
             COMMAND vtd_static_verify_tests)
endif()

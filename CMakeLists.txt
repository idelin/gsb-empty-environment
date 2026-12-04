cmake_minimum_required(VERSION 3.16)
project(eapfast LANGUAGES CXX)

option(EAPFAST_BUILD_TESTS "Build EAP-FAST unit tests" ON)

add_library(eapfast
    src/crypto.cpp
    src/crypto_binding.cpp
    src/pac.cpp
    src/session.cpp
    src/tlv.cpp
    src/types.cpp
)
add_library(eapfast::eapfast ALIAS eapfast)

target_compile_features(eapfast PUBLIC cxx_std_17)
set_target_properties(eapfast PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(eapfast
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(eapfast PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS eapfast
    EXPORT eapfastTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(EXPORT eapfastTargets
    FILE eapfastTargets.cmake
    NAMESPACE eapfast::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/eapfast
)
install(DIRECTORY include/eapfast DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(EAPFAST_BUILD_TESTS)
    enable_testing()
    add_executable(eapfast_tests tests/test_eapfast.cpp)
    target_link_libraries(eapfast_tests PRIVATE eapfast::eapfast)
    set_target_properties(eapfast_tests PROPERTIES CXX_STANDARD 17
                           CXX_STANDARD_REQUIRED ON
                           CXX_EXTENSIONS OFF)
    add_test(NAME eapfast_tests COMMAND eapfast_tests)
endif()

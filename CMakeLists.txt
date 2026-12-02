cmake_minimum_required(VERSION 3.16)

project(iec104_guard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(iec104
    src/iec104.cpp
)
add_library(iec104::iec104 ALIAS iec104)

target_include_directories(iec104
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(iec104 PRIVATE /W4)
else()
    target_compile_options(iec104 PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(IEC104_BUILD_TESTS "Build the IEC 60870-5-104 verification tests" ON)

if(IEC104_BUILD_TESTS)
    include(CTest)
    add_executable(iec104_tests
        tests/test_iec104.cpp
    )
    target_link_libraries(iec104_tests PRIVATE iec104)
    if(MSVC)
        target_compile_options(iec104_tests PRIVATE /W4)
    else()
        target_compile_options(iec104_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME iec104_tests COMMAND iec104_tests)
endif()

include(GNUInstallDirs)
install(TARGETS iec104
    EXPORT iec104Targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT iec104Targets
    NAMESPACE iec104::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/iec104
)

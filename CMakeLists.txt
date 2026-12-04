cmake_minimum_required(VERSION 3.16)
project(tcp_ao_library VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TCP_AO_BUILD_TESTS "Build TCP-AO unit tests" ON)

# Some minimal Command Line Tools environments expose /usr/bin/ar as an
# xcode-select shim while the real archiver lives next to the compiler.
if(APPLE AND CMAKE_AR MATCHES "^/usr/bin/ar$")
    get_filename_component(_tcp_ao_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_tcp_ao_tool_bin "${_tcp_ao_cxx_real}" DIRECTORY)
    if(EXISTS "${_tcp_ao_tool_bin}/ar")
        set(CMAKE_AR "${_tcp_ao_tool_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
        if(EXISTS "${_tcp_ao_tool_bin}/ranlib")
            set(CMAKE_RANLIB "${_tcp_ao_tool_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

add_library(tcp_ao STATIC
    src/crypto.cpp
    src/address.cpp
    src/packet.cpp
    src/mkt.cpp
    src/sne.cpp
    src/session.cpp
)

target_include_directories(tcp_ao PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(tcp_ao PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(tcp_ao PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(TCP_AO_BUILD_TESTS)
    enable_testing()
    add_executable(tcp_ao_tests tests/test_tcp_ao.cpp)
    target_link_libraries(tcp_ao_tests PRIVATE tcp_ao)
    target_compile_features(tcp_ao_tests PRIVATE cxx_std_17)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(tcp_ao_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME tcp_ao_unit_tests COMMAND tcp_ao_tests)
endif()

include(GNUInstallDirs)
install(TARGETS tcp_ao
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/tcp_ao
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

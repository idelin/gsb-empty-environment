cmake_minimum_required(VERSION 3.16)

if(APPLE)
    set(_NRPC_COMMAND_LINE_TOOLS_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_NRPC_COMMAND_LINE_TOOLS_BIN}/ar" AND NOT CMAKE_AR)
        set(CMAKE_AR "${_NRPC_COMMAND_LINE_TOOLS_BIN}/ar"
            CACHE FILEPATH "Archiver for the NRPC library" FORCE)
        set(CMAKE_RANLIB "${_NRPC_COMMAND_LINE_TOOLS_BIN}/ranlib"
            CACHE FILEPATH "Ranlib for the NRPC library" FORCE)
    endif()
    unset(_NRPC_COMMAND_LINE_TOOLS_BIN)
endif()

project(nrpc_secure_channel CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NRPC_BUILD_TESTS "Build the NRPC secure-channel test suite" ON)

add_library(nrpc_secure_channel STATIC
    src/nrpc_secure_channel.cpp
)

target_include_directories(nrpc_secure_channel PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

include(GNUInstallDirs)
install(TARGETS nrpc_secure_channel
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

if(MSVC)
    target_compile_options(nrpc_secure_channel PRIVATE /W4 /permissive-)
else()
    target_compile_options(nrpc_secure_channel PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
    )
endif()

if(NRPC_BUILD_TESTS)
    enable_testing()
    find_package(Threads REQUIRED)

    add_executable(nrpc_tests
        tests/test_nrpc.cpp
        tests/reference_crypto.cpp
    )

    target_link_libraries(nrpc_tests PRIVATE
        nrpc_secure_channel
        Threads::Threads
    )

    if(MSVC)
        target_compile_options(nrpc_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(nrpc_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
        )
    endif()

    add_test(NAME nrpc_secure_channel_tests COMMAND nrpc_tests)
endif()

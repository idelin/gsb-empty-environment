cmake_minimum_required(VERSION 3.16)
# Preserve the scaffold project id; the delivered library target is `doe`.
project(w04_6e7e684e7a LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(DOE_BUILD_TESTS "Build DOE library unit and concurrency tests" ON)
option(DOE_BUILD_EXAMPLES "Build the security agent demo" ON)

add_library(doe STATIC
    src/types.cpp
    src/whitelist.cpp
    src/frame_parser.cpp
    src/assembler.cpp
    src/audit.cpp
    src/session.cpp
    src/mailbox.cpp
    src/discovery.cpp
    src/agent.cpp
)

add_library(doe::doe ALIAS doe)

target_include_directories(doe PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(doe PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(doe PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
        -Wno-unused-parameter
    )
endif()

find_package(Threads REQUIRED)
target_link_libraries(doe PUBLIC Threads::Threads)

include(GNUInstallDirs)
install(TARGETS doe
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/doe DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(DOE_BUILD_TESTS)
    enable_testing()
    add_executable(doe_tests tests/test_doe.cpp)
    target_link_libraries(doe_tests PRIVATE doe)
    if(MSVC)
        target_compile_options(doe_tests PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(doe_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
    add_test(NAME doe_unit_tests COMMAND doe_tests)
endif()

if(DOE_BUILD_EXAMPLES)
    add_executable(doe_agent_demo examples/security_agent_demo.cpp)
    target_link_libraries(doe_agent_demo PRIVATE doe)
    if(MSVC)
        target_compile_options(doe_agent_demo PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(doe_agent_demo PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
    add_test(NAME doe_agent_demo COMMAND doe_agent_demo)
endif()

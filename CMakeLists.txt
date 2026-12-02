cmake_minimum_required(VERSION 3.16)
# Some minimal macOS sandboxes expose /usr/bin/ar as an xcode-select stub while
# the Command Line Tools themselves contain a working ar/ranlib. Prefer the
# real tools on fresh Apple builds unless the caller supplied CMAKE_AR.
if(APPLE AND NOT CMAKE_AR AND EXISTS
        "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive tool" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static archive index tool" FORCE)
endif()

project(w03_44f21fabcf CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ffa_verify STATIC
    src/error.cpp
    src/descriptor_parser.cpp
    src/registry.cpp
)

target_include_directories(ffa_verify PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(ffa_verify PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wconversion
    )
endif()

option(FFA_VERIFY_BUILD_TESTS "Build FF-A verifier unit tests" ON)

if(FFA_VERIFY_BUILD_TESTS)
    enable_testing()
    add_executable(ffa_verify_tests
        tests/test_ffa_verify.cpp
    )
    target_link_libraries(ffa_verify_tests PRIVATE ffa_verify)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(ffa_verify_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
        )
    endif()

    add_test(NAME ffa_verify_tests COMMAND ffa_verify_tests)
endif()

option(FFA_VERIFY_BUILD_EXAMPLES "Build FF-A verifier examples" ON)

if(FFA_VERIFY_BUILD_EXAMPLES)
    add_executable(ffa_verify_example examples/basic_usage.cpp)
    target_link_libraries(ffa_verify_example PRIVATE ffa_verify)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(ffa_verify_example PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
        )
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS ffa_verify
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)

cmake_minimum_required(VERSION 3.16)

# On macOS, /usr/bin/ar can be an xcode-select shim that fails when no
# developer directory is selected, while the real archiver ships with the
# Command Line Tools.  Prefer the CLT archive tools before project() detects
# CMAKE_AR; on other platforms (or without CLT) the normal detection applies.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w07_8d28f77f22 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(AMF3_BUILD_TESTS "Build the adversarial unit-test suite" ON)
option(AMF3_BUILD_CLI "Build the amf3_decode command-line front-end" ON)
option(AMF3_BUILD_EXAMPLES "Build the embedding usage example" ON)

add_library(amf3_secure STATIC
    src/error.cpp
    src/value.cpp
    src/parser.cpp
    src/writer.cpp
)

target_include_directories(amf3_secure PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(amf3_secure PRIVATE -Wall -Wextra -Wpedantic)
endif()

set_target_properties(amf3_secure PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(AMF3_BUILD_CLI)
    add_executable(amf3_decode tools/amf3_decode.cpp)
    target_link_libraries(amf3_decode PRIVATE amf3_secure)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(amf3_decode PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(AMF3_BUILD_EXAMPLES)
    add_executable(amf3_usage examples/amf3_usage.cpp)
    target_link_libraries(amf3_usage PRIVATE amf3_secure)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(amf3_usage PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS amf3_secure
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/amf3
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if(AMF3_BUILD_CLI)
    install(TARGETS amf3_decode RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(AMF3_BUILD_TESTS)
    enable_testing()

    add_executable(amf3_tests
        tests/test_main.cpp
        tests/test_u29.cpp
        tests/test_legal_containers.cpp
        tests/test_legal_objects.cpp
        tests/test_attacks_format.cpp
        tests/test_attacks_security.cpp
        tests/test_roundtrip.cpp
    )
    target_link_libraries(amf3_tests PRIVATE amf3_secure)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(amf3_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME amf3_adversarial_suite
             COMMAND amf3_tests)

    if(AMF3_BUILD_CLI)
        set(AMF3_CLI $<TARGET_FILE:amf3_decode>)

        add_test(NAME cli_accept_undefined COMMAND ${AMF3_CLI} --hex 00)
        add_test(NAME cli_accept_string COMMAND ${AMF3_CLI} --hex 060b68656c6c6f)
        add_test(NAME cli_accept_complex_traits
                 COMMAND ${AMF3_CLI} --hex 0905010a1301037604050a010409)

        add_test(NAME cli_reject_u29_truncation COMMAND ${AMF3_CLI} --hex 0480)
        set_tests_properties(cli_reject_u29_truncation PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_reject_string_ref_oob COMMAND ${AMF3_CLI} --hex 0600)
        set_tests_properties(cli_reject_string_ref_oob PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_reject_traits_ref_oob COMMAND ${AMF3_CLI} --hex 0a01)
        set_tests_properties(cli_reject_traits_ref_oob PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_reject_self_cycle COMMAND ${AMF3_CLI} --hex 0903010900)
        set_tests_properties(cli_reject_self_cycle PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_reject_huge_vector COMMAND ${AMF3_CLI} --hex 0fffffffff00)
        set_tests_properties(cli_reject_huge_vector PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_reject_nested_bomb
                 COMMAND ${AMF3_CLI} --hex
                 09030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030109030100)
        set_tests_properties(cli_reject_nested_bomb PROPERTIES WILL_FAIL TRUE)
    endif()
endif()

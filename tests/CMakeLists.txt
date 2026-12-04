add_executable(xz_audit_tests
    test_main.cpp
    test_crc.cpp
    test_vli.cpp
    test_valid_streams.cpp
    test_golden.cpp
    test_malformed.cpp)

target_include_directories(xz_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include)

target_compile_definitions(xz_audit_tests PRIVATE
    XZ_AUDIT_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")

if(MSVC)
    target_compile_options(xz_audit_tests PRIVATE /W4)
else()
    target_compile_options(xz_audit_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

target_link_libraries(xz_audit_tests PRIVATE xz_audit)

if(XZ_AUDIT_SANITIZE)
    target_compile_options(xz_audit_tests PRIVATE -fsanitize=address,undefined
                                                  -fno-omit-frame-pointer)
    target_link_options(xz_audit_tests PRIVATE -fsanitize=address,undefined)
endif()

add_test(NAME xz_audit_unit COMMAND xz_audit_tests)

set_tests_properties(xz_audit_unit PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

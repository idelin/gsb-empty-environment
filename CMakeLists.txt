cmake_minimum_required(VERSION 3.16)
project(w30_1a1724a4a1 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(dotnet_audit STATIC
    src/audit.cpp
    src/metadata_parser.cpp
    src/pe_parser.cpp
    src/policy.cpp
    src/sha256.cpp
)
target_include_directories(dotnet_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(dotnet_audit PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_options(dotnet_audit PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(dotnet_audit PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

enable_testing()
add_executable(dotnet_audit_tests
    tests/test_fixture.hpp
    tests/test_main.cpp
)
target_link_libraries(dotnet_audit_tests PRIVATE dotnet_audit)
if(MSVC)
    target_compile_options(dotnet_audit_tests PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(dotnet_audit_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()
add_test(NAME dotnet_audit_tests COMMAND dotnet_audit_tests)

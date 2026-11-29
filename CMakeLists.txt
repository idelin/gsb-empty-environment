cmake_minimum_required(VERSION 3.16)
project(cmaf_audit LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cmaf_audit STATIC
    src/auditor.cpp
    src/box_parser.cpp
    src/samples.cpp
    src/cenc.cpp
)
target_include_directories(cmaf_audit
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(cmaf_audit PRIVATE
    -Wall -Wextra -Wconversion -Werror -Wpedantic
)

enable_testing()
add_executable(cmaf_audit_tests
    tests/test_main.cpp
    tests/test_mp4_builder.cpp
    tests/test_fragment_builder.cpp
    tests/test_box_parser.cpp
    tests/test_samples.cpp
    tests/test_cenc.cpp
)
target_include_directories(cmaf_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(cmaf_audit_tests PRIVATE cmaf_audit)
target_compile_options(cmaf_audit_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror -Wpedantic
)
add_test(NAME cmaf_audit_tests COMMAND cmaf_audit_tests)

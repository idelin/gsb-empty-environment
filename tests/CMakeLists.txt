add_executable(bissca_tests
    main.cpp
    test_framework.cpp
    test_crypto.cpp
    test_emm.cpp
    test_ecm.cpp
    test_dataplane.cpp
    test_integration.cpp
)

target_include_directories(bissca_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
)

target_link_libraries(bissca_tests PRIVATE bissca)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bissca_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME bissca_unit COMMAND bissca_tests)

# Run the verbose suite directly as a convenient target.
add_custom_target(check COMMAND bissca_tests DEPENDS bissca_tests)

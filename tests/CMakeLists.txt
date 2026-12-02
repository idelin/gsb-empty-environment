# Test support library: dependency-free AES-128-CCM oracle and KNX frame
# builders used by the scenario tests.
add_library(knx_test_support STATIC
    support/aes128_ccm.cpp
    support/frame_builder.cpp
)

target_include_directories(knx_test_support PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
)
target_link_libraries(knx_test_support PUBLIC knx_firewall)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(knx_test_support PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

add_executable(knx_firewall_tests
    test_main.cpp
    test_crypto_kat.cpp
    test_secure_unwrap.cpp
    test_replay.cpp
    test_ccm_tamper.cpp
    test_cemi_tlv.cpp
    test_acl.cpp
)

target_include_directories(knx_firewall_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(knx_firewall_tests PRIVATE
    knx_test_support
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(knx_firewall_tests PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

add_test(NAME knx_firewall_tests COMMAND knx_firewall_tests)

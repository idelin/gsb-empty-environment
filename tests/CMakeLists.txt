add_executable(rpc_audit_tests
    test_main.cpp
    test_pdu_layer.cpp
    test_ndr_layer.cpp
    test_engine_scenarios.cpp
)

target_link_libraries(rpc_audit_tests PRIVATE gsb_rpc_audit)

if(NOT MSVC)
    target_compile_options(rpc_audit_tests PRIVATE
        -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

add_test(NAME rpc_audit_unit_tests
         COMMAND rpc_audit_tests
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

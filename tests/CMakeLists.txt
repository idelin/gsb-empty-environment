set(MPTCP_TESTS
    test_dss
    test_reassembly
    test_receiver
    test_sender
    test_integration)

foreach(test_name IN LISTS MPTCP_TESTS)
    add_executable(${test_name} ${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE mptcp::mptcp)
    target_compile_options(${test_name} PRIVATE ${MPTCP_STRICT_WARNINGS})
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

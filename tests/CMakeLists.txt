add_executable(ebpf_verify_tests
    main.cpp
    test_map.cpp
    test_layout.cpp
    test_tailcall.cpp
    test_integration.cpp)
target_include_directories(ebpf_verify_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ebpf_verify_tests PRIVATE ebpf_verify)
target_compile_options(ebpf_verify_tests PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -pedantic -Werror)
add_test(NAME ebpf_verify_tests COMMAND ebpf_verify_tests)

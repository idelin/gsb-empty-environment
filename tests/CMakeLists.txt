foreach(test_target
        test_codec
        test_greeting_command
        test_session_pipe
        test_router
        test_three_hop
        test_stress)
    add_executable(${test_target} ${test_target}.cpp)
    target_link_libraries(${test_target} PRIVATE zmtp)
    target_include_directories(${test_target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${test_target} PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
        )
    endif()
    add_test(NAME ${test_target} COMMAND ${test_target})
endforeach()

set(SPDMV_TEST_SOURCES
    test_main.cpp
    test_sha.cpp
    test_messages.cpp
    test_capabilities.cpp
    test_algorithms.cpp
    test_measurement.cpp
    test_transcript.cpp
    test_challenge.cpp
    test_handshake.cpp
    test_state_machine.cpp
)

add_executable(spdmv_tests ${SPDMV_TEST_SOURCES})
target_link_libraries(spdmv_tests PRIVATE spdmv)
target_include_directories(spdmv_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

if(MSVC)
    target_compile_options(spdmv_tests PRIVATE /W4)
else()
    target_compile_options(spdmv_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_test(NAME spdmv_all_tests COMMAND spdmv_tests)

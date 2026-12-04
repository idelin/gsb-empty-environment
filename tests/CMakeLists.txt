add_executable(pana_tests
    test_main.cpp
    test_crypto.cpp
    test_wire.cpp
    test_avp.cpp
    test_auth.cpp
    test_fsm.cpp
    test_security.cpp
)

target_link_libraries(pana_tests PRIVATE pana_engine)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(pana_tests PRIVATE
        -Wall -Wextra -Wpedantic
        -Wno-unused-parameter
    )
endif()

add_test(NAME pana_unit_tests COMMAND pana_tests)

# Allow filtering when iterating: ctest -R pana_unit_tests --output-on-failure
# runs the full suite; the binary also accepts a name substring filter.

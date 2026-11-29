add_executable(audit_guard_tests
  test_main.cpp
  test_wire.cpp
  test_semantic.cpp
  test_policy.cpp
)

target_link_libraries(audit_guard_tests PRIVATE audit_guard)

target_compile_options(audit_guard_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Werror
)

add_test(NAME audit_guard_tests COMMAND audit_guard_tests)

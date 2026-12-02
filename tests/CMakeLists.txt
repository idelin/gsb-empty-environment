add_executable(u2f_tests
  test_main.cpp
  test_sha256.cpp
  test_der.cpp
  test_client_data.cpp
  test_registration.cpp
  test_authentication.cpp
  test_e2e_flow.cpp
)

target_include_directories(u2f_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(u2f_tests PRIVATE
  u2fverify
  u2f_warnings
)

add_test(NAME u2f_unit_tests COMMAND u2f_tests)

set_tests_properties(u2f_unit_tests PROPERTIES
  TIMEOUT 120
  LABELS "u2f;unit"
)

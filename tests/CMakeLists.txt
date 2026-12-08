add_executable(gsb_unit_tests test_mpsc_ring.cpp)
gsb_configure_target(gsb_unit_tests)
add_test(NAME unit_tests COMMAND gsb_unit_tests)

add_executable(gsb_stress_test stress_mpsc_ring.cpp)
gsb_configure_target(gsb_stress_test)
add_test(NAME stress_quick COMMAND gsb_stress_test --quick)
set_tests_properties(stress_quick PROPERTIES TIMEOUT 600)

# The default workload is a stronger 8-producer run; useful for a plain
# `ctest` but the extreme sanitizer runs are driven by scripts/validate.sh.
add_test(NAME stress_default COMMAND gsb_stress_test)
set_tests_properties(stress_default PROPERTIES TIMEOUT 600)

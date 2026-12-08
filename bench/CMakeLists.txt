add_executable(gsb_bench bench_mpsc_ring.cpp)
gsb_configure_target(gsb_bench)

# Fast smoke test for CTest; the 12 M fps gate is enforced by
# scripts/run_bench.sh with the full contended profile.
add_test(NAME bench_smoke COMMAND gsb_bench --quick)
set_tests_properties(bench_smoke PROPERTIES TIMEOUT 120)

#include <cstdio>

#include "test_util.h"

void run_mpam_tests();
void run_spe_tests();

int main() {
  run_mpam_tests();
  run_spe_tests();
  std::printf("%d checks, %d failures\n", testutil::check_count(),
              testutil::failure_count());
  return testutil::failure_count() == 0 ? 0 : 1;
}

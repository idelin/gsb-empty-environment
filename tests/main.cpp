#include "test_framework.hpp"

#include <cstdio>
#include <cstring>

int main(int argc, char **argv) {
  const char *filter = (argc > 1) ? argv[1] : nullptr;
  int executed = 0;
  for (const ptan_test::TestCase &test : ptan_test::testRegistry()) {
    if (filter != nullptr &&
        std::strstr(test.name.c_str(), filter) == nullptr) {
      continue;
    }
    std::printf("[ RUN  ] %s\n", test.name.c_str());
    test.run();
    ++executed;
    std::printf("[ PASS ] %s\n", test.name.c_str());
  }

  std::printf("\n%zu checks, %d failures, %d tests\n",
              static_cast<std::size_t>(ptan_test::checkCount()),
              ptan_test::failureCount(), executed);
  return ptan_test::failureCount() == 0 ? 0 : 1;
}

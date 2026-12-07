#include "test_framework.hpp"

#include <exception>

namespace uwb_test {

std::vector<TestEntry>& testRegistry() {
    static std::vector<TestEntry> registry;
    return registry;
}

Counters& counters() {
    static Counters instance;
    return instance;
}

void checkCondition(bool ok, const char* expression, const char* file, int line) {
    ++counters().checks;
    if (!ok) {
        ++counters().failures;
        std::fprintf(stderr, "  [CHECK FAILED] %s:%d: %s\n", file, line, expression);
    }
}

int runAll() {
    int ran = 0;
    for (const TestEntry& entry : testRegistry()) {
        std::printf("[ RUN  ] %s\n", entry.name);
        try {
            entry.fn();
        } catch (const std::exception& ex) {
            checkCondition(false, ("uncaught std::exception: " + std::string(ex.what())).c_str(),
                           __FILE__, __LINE__);
        } catch (...) {
            checkCondition(false, "uncaught unknown exception", __FILE__, __LINE__);
        }
        ++ran;
    }
    std::printf("\n==== %d test cases, %d assertions, %d failures ====\n",
                ran, counters().checks, counters().failures);
    return counters().failures == 0 ? 0 : 1;
}

} // namespace uwb_test

int main() {
    return uwb_test::runAll();
}

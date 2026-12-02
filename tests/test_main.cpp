#include "spdmv_test.hpp"

#include "spdmv/spdmv.hpp"

namespace spdmv_test {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

int& failures() {
    static int value = 0;
    return value;
}

int& checks() {
    static int value = 0;
    return value;
}

int runAll() {
    std::printf("spdmv test suite: %zu test cases\n", registry().size());
    for (const TestCase& test : registry()) {
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        int before = failures();
        test.fn();
        if (failures() == before) {
            std::printf("[ OK   ] %s\n", test.name.c_str());
        } else {
            std::printf("[ FAIL ] %s\n", test.name.c_str());
        }
    }
    std::printf("\n%d checks, %d failures across %zu tests\n", checks(),
                failures(), registry().size());
    return failures() == 0 ? 0 : 1;
}

}  // namespace spdmv_test

int main(int argc, char** argv) {
    if (argc > 1) {
        // Optional substring filter for interactive debugging, e.g.
        //   spdmv_tests handshake
        std::string filter = argv[1];
        int before = spdmv_test::failures();
        int ran = 0;
        for (const spdmv_test::TestCase& test : spdmv_test::registry()) {
            if (test.name.find(filter) == std::string::npos) continue;
            std::printf("[ RUN  ] %s\n", test.name.c_str());
            int f0 = spdmv_test::failures();
            test.fn();
            std::printf("[ %s ] %s\n",
                        spdmv_test::failures() == f0 ? "OK   " : "FAIL ",
                        test.name.c_str());
            ++ran;
        }
        std::printf("filtered run: %d tests, %d failures\n", ran,
                    spdmv_test::failures() - before);
        return spdmv_test::failures() == 0 ? 0 : 1;
    }
    return spdmv_test::runAll();
}

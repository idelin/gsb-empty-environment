// SPDX-License-Identifier: MIT
//
// Minimal dependency-free unit test framework for the virtio-iommu
// component.  It only uses the C++ standard library and is intentionally
// small: TEST_CASE registers a function, CHECK/CHECK_EQ record failures
// without aborting the whole run, and run_all() returns the failure count.

#ifndef VIRTIO_IOMMU_TEST_FRAMEWORK_HPP
#define VIRTIO_IOMMU_TEST_FRAMEWORK_HPP

#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace viommu_test {

struct TestCase {
    std::string name;
    std::function<void()> body;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int& failure_count() {
    static int count = 0;
    return count;
}

inline int& check_count() {
    static int count = 0;
    return count;
}

struct Registration {
    Registration(const char* name, std::function<void()> body) {
        registry().push_back(TestCase{name, std::move(body)});
    }
};

inline void record_failure(const char* file, int line, const std::string& message) {
    ++failure_count();
    std::printf("  FAIL %s:%d: %s\n", file, line, message.c_str());
}

inline int run_all() {
    int passed_cases = 0;
    for (const TestCase& test : registry()) {
        const int failures_before = failure_count();
        const int checks_before = check_count();
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        try {
            test.body();
        } catch (const std::exception& ex) {
            record_failure("<exception>", 0, std::string("uncaught exception: ") + ex.what());
        } catch (...) {
            record_failure("<unknown>", 0, "uncaught unknown exception");
        }
        const int case_checks = check_count() - checks_before;
        const int case_failures = failure_count() - failures_before;
        if (case_failures == 0) {
            ++passed_cases;
            std::printf("[  OK  ] %s (%d checks)\n", test.name.c_str(), case_checks);
        } else {
            std::printf("[ FAIL ] %s (%d/%d checks failed)\n",
                        test.name.c_str(), case_failures, case_checks);
        }
    }
    std::printf("\n%d/%zu test cases passed; %d checks total, %d failures\n",
                passed_cases, registry().size(), check_count(), failure_count());
    return failure_count() == 0 ? 0 : 1;
}

}  // namespace viommu_test

#define VIOMMU_TEST_CASE(name)                                                                  \
    static void viommu_test_body_##name();                                                      \
    static ::viommu_test::Registration viommu_test_reg_##name(                                   \
        #name, &viommu_test_body_##name);                                                        \
    static void viommu_test_body_##name()

#define VIOMMU_CHECK(condition)                                                                 \
    do {                                                                                        \
        ++::viommu_test::check_count();                                                        \
        if (!(condition)) {                                                                    \
            ::viommu_test::record_failure(__FILE__, __LINE__,                                    \
                                          std::string("CHECK failed: ") + #condition);        \
        }                                                                                       \
    } while (0)

#define VIOMMU_CHECK_EQ(actual, expected)                                                      \
    do {                                                                                        \
        ++::viommu_test::check_count();                                                        \
        auto viommu_actual_ = (actual);                                                        \
        auto viommu_expected_ = (expected);                                                    \
        if (!(viommu_actual_ == viommu_expected_)) {                                             \
            std::ostringstream viommu_stream_;                                                  \
            viommu_stream_ << "CHECK_EQ failed: " #actual " == " #expected                     \
                           << " (actual=" << viommu_actual_                                    \
                           << ", expected=" << viommu_expected_ << ")";                          \
            ::viommu_test::record_failure(__FILE__, __LINE__, viommu_stream_.str());           \
        }                                                                                       \
    } while (0)

#endif  // VIRTIO_IOMMU_TEST_FRAMEWORK_HPP

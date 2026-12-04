#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#include "gsb/rpc_audit.hpp"

namespace rpc_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& test_cases() {
    static std::vector<TestCase> cases;
    return cases;
}

inline int& failure_count() {
    static int failures = 0;
    return failures;
}

inline int& check_count() {
    static int checks = 0;
    return checks;
}

inline void register_test(const std::string& name, std::function<void()> fn) {
    test_cases().push_back(TestCase{name, std::move(fn)});
}

inline void report_failure(const char* file, int line, const std::string& detail) {
    ++failure_count();
    std::printf("  FAIL %s:%d: %s\n", file, line, detail.c_str());
}

inline const gsb::rpc::Alert* find_alert(const gsb::rpc::AuditReport& report,
                                         gsb::rpc::AlertCode code) {
    for (const auto& alert : report.alerts) {
        if (alert.code == code) return &alert;
    }
    return nullptr;
}

inline bool has_alert(const gsb::rpc::AuditReport& report,
                      gsb::rpc::AlertCode code) {
    return find_alert(report, code) != nullptr;
}

inline std::string alert_summary(const gsb::rpc::AuditReport& report) {
    std::ostringstream out;
    for (const auto& alert : report.alerts) {
        out << "[" << alert.code_name << " " << gsb::rpc::severity_name(alert.severity)
            << " off=" << alert.offset << " " << alert.message << "] ";
    }
    return out.str();
}

}  // namespace rpc_test

#define RPC_CHECK(cond)                                                                 \
    do {                                                                                \
        ++::rpc_test::check_count();                                                    \
        if (!(cond)) {                                                                  \
            ::rpc_test::report_failure(__FILE__, __LINE__, "CHECK failed: " #cond);     \
        }                                                                               \
    } while (0)

#define RPC_CHECK_EQ(actual, expected)                                                  \
    do {                                                                                \
        ++::rpc_test::check_count();                                                    \
        auto rpc_check_actual_ = (actual);                                              \
        auto rpc_check_expected_ = (expected);                                          \
        if (!(rpc_check_actual_ == rpc_check_expected_)) {                               \
            std::ostringstream rpc_check_os_;                                           \
            rpc_check_os_ << "CHECK_EQ failed: " #actual " == " #expected               \
                          << " (actual=" << rpc_check_actual_                          \
                          << ", expected=" << rpc_check_expected_ << ")";               \
            ::rpc_test::report_failure(__FILE__, __LINE__, rpc_check_os_.str());        \
        }                                                                               \
    } while (0)

#define RPC_CHECK_ALERT(report, code)                                                   \
    do {                                                                                \
        ++::rpc_test::check_count();                                                    \
        if (!::rpc_test::has_alert((report), (code))) {                                 \
            ::rpc_test::report_failure(__FILE__, __LINE__,                              \
                                       std::string("expected alert ") +                 \
                                           gsb::rpc::alert_code_name(code) +            \
                                           "; got: " +                                 \
                                           ::rpc_test::alert_summary(report));          \
        }                                                                               \
    } while (0)

#define RPC_CHECK_NO_ERRORS(report)                                                     \
    do {                                                                                \
        ++::rpc_test::check_count();                                                    \
        for (const auto& rpc_alert_ : (report).alerts) {                                \
            if (rpc_alert_.is_error_or_worse()) {                                       \
                ::rpc_test::report_failure(                                             \
                    __FILE__, __LINE__,                                                 \
                    std::string("unexpected ") + rpc_alert_.code_name + ": " +         \
                        rpc_alert_.message);                                            \
            }                                                                           \
        }                                                                               \
    } while (0)

// Define a test function and self-register it.  Each test translation unit may
// declare many RPC_TEST cases; a unique static registrar is generated.
#define RPC_TEST(NAME)                                                                  \
    static void rpc_test_case_impl_##NAME();                                            \
    namespace {                                                                         \
    struct RpcTestRegistrar_##NAME {                                                    \
        RpcTestRegistrar_##NAME() {                                                     \
            ::rpc_test::register_test(#NAME, &rpc_test_case_impl_##NAME);               \
        }                                                                               \
    } rpc_test_registrar_##NAME;                                                        \
    }                                                                                   \
    static void rpc_test_case_impl_##NAME()

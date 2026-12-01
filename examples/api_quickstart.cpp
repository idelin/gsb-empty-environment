// Minimal embedding example for the sepolicy_gate library.
//
// Build: the CMake project builds the `sepolicy_gate_demo` target.
// Run:   sepolicy_gate_demo [policy-file]
//
// Without an argument it gates a small embedded compliant policy and prints a
// one-line summary. With a path it runs the full gate on that document.
#include "sepolicy_gate/gate.h"

#include <iostream>
#include <string>

namespace {

const char* kEmbeddedCompliantPolicy = R"(attribute domain;
attribute mcs_constrained_type;

type httpd_t;
type httpd_exec_t;
type httpd_worker_t;
type init_t;

typeattribute httpd_t domain;
typeattribute httpd_worker_t domain;
typeattribute httpd_t mcs_constrained_type;

mcs_label httpd_t c1;

allow httpd_t httpd_exec_t:file { read open execute getattr };
type_transition httpd_t httpd_exec_t:process httpd_worker_t;
allow httpd_t httpd_worker_t:process transition;
allow httpd_worker_t httpd_exec_t:file entrypoint;

neverallow httpd_t init_t:process { ptrace dyntransition setcurrent };
)";

} // namespace

int main(int argc, char** argv) {
    sepgate::GateOptions options;
    sepgate::GateReport report =
        argc > 1 ? sepgate::runGateFile(argv[1], options)
                 : sepgate::runGateText(kEmbeddedCompliantPolicy,
                                        "<embedded-compliant.te>", options);

    std::cout << "sepolicy_gate demo: passed=" << (report.passed ? "true" : "false")
              << " findings=" << report.findings.size()
              << " escape_paths=" << report.analysis.escapePaths.size()
              << " neverallow_violations=" << report.analysis.neverallowViolations
              << '\n';

    for (const sepgate::Finding& finding : report.findings) {
        std::cout << "  [" << sepgate::severityName(finding.severity) << "] "
                  << finding.code << ": " << finding.message << '\n';
    }
    return report.passed ? 0 : 1;
}

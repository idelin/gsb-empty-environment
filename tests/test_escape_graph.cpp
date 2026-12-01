#include "test_framework.hpp"
#include "test_helpers.hpp"
#include "scenario_policies.hpp"

#include "sepolicy_gate/gate.h"

#include <algorithm>

namespace sepgate_test {

bool stepHasPerm(const sepgate::EscapeStep& step, const std::string& perm) {
    return std::find(step.permissions.begin(), step.permissions.end(), perm) !=
           step.permissions.end();
}

void test_two_hop_write_script_transition_detected() {
    sepgate::GateReport report = gateText(kTwoHopEscapePolicy);
    SEGATE_CHECK(!report.passed);

    const sepgate::Finding* pathFinding = findFinding(report, "PRIV_ESCAPE_PATH");
    SEGATE_CHECK(pathFinding != nullptr);

    const auto& paths = report.analysis.escapePaths;
    SEGATE_CHECK(paths.size() >= 1);
    if (paths.empty()) {
        return;
    }

    const sepgate::EscapePath& path = paths.front();
    SEGATE_CHECK_EQ(2, path.hops);
    SEGATE_CHECK_EQ(3u, path.nodes.size());
    SEGATE_CHECK_STR_EQ("httpd_t", path.nodes[0]);
    SEGATE_CHECK_STR_EQ("httpd_cgi_t", path.nodes[1]);
    SEGATE_CHECK_STR_EQ("init_t", path.nodes[2]);
    SEGATE_CHECK_STR_EQ("init_t", path.target);
    SEGATE_CHECK_EQ(2u, path.steps.size());

    SEGATE_CHECK_STR_EQ("write-transition", path.steps[0].mechanism);
    SEGATE_CHECK_STR_EQ("httpd_t", path.steps[0].from);
    SEGATE_CHECK_STR_EQ("httpd_cgi_t", path.steps[0].to);
    SEGATE_CHECK_STR_EQ("cgi_script_t", path.steps[0].fileType);
    SEGATE_CHECK(stepHasPerm(path.steps[0], "write") ||
                 stepHasPerm(path.steps[0], "append") ||
                 stepHasPerm(path.steps[0], "create"));

    SEGATE_CHECK_STR_EQ("write-transition", path.steps[1].mechanism);
    SEGATE_CHECK_STR_EQ("httpd_cgi_t", path.steps[1].from);
    SEGATE_CHECK_STR_EQ("init_t", path.steps[1].to);
    SEGATE_CHECK_STR_EQ("init_script_t", path.steps[1].fileType);
    SEGATE_CHECK(!path.steps[1].locations.empty());

    // The primitive graph must contain the backing edges.
    bool sawWriteEdge = false;
    bool sawEntrypointEdge = false;
    for (const sepgate::GraphEdge& edge : report.analysis.graph.edges) {
        if (edge.kind == "file-write" && edge.from == "httpd_t" &&
            edge.to == "cgi_script_t") {
            sawWriteEdge = true;
        }
        if (edge.kind == "file-entrypoint" && edge.from == "init_t" &&
            edge.to == "init_script_t") {
            sawEntrypointEdge = true;
        }
    }
    SEGATE_CHECK(sawWriteEdge);
    SEGATE_CHECK(sawEntrypointEdge);
}

void test_two_hop_without_write_control_is_safe() {
    sepgate::GateReport report = gateText(kTwoHopNoWritePolicy);
    SEGATE_CHECK_EQ(0, countCode(report, "PRIV_ESCAPE_PATH"));
    SEGATE_CHECK(report.analysis.escapePaths.empty());
    SEGATE_CHECK(report.passed);
}

void test_ptrace_injection_path_detected() {
    sepgate::GateReport report = gateText(kInjectionPolicy);
    SEGATE_CHECK(!report.passed);
    SEGATE_CHECK(hasCode(report, "PRIV_ESCAPE_PATH"));

    const auto& paths = report.analysis.escapePaths;
    SEGATE_CHECK(paths.size() >= 1);
    if (paths.empty()) {
        return;
    }
    const sepgate::EscapePath& path = paths.front();
    SEGATE_CHECK_EQ(1, path.hops);
    SEGATE_CHECK_STR_EQ("container_t", path.nodes[0]);
    SEGATE_CHECK_STR_EQ("kernel_t", path.nodes[1]);
    SEGATE_CHECK_STR_EQ("process-injection", path.steps[0].mechanism);
    SEGATE_CHECK(stepHasPerm(path.steps[0], "ptrace"));
}

void test_policy_self_modification_path_detected() {
    sepgate::GateReport report = gateText(kPolicyControlPolicy);
    SEGATE_CHECK(!report.passed);
    SEGATE_CHECK(hasCode(report, "PRIV_ESCAPE_PATH"));

    const auto& paths = report.analysis.escapePaths;
    SEGATE_CHECK(paths.size() >= 1);
    if (paths.empty()) {
        return;
    }
    const sepgate::EscapePath& path = paths.front();
    SEGATE_CHECK_EQ(1, path.hops);
    SEGATE_CHECK_STR_EQ("httpd_t", path.nodes[0]);
    SEGATE_CHECK_STR_EQ(sepgate::kPolicyControlNode, path.nodes[1]);
    SEGATE_CHECK_STR_EQ("policy-control", path.steps[0].mechanism);
    SEGATE_CHECK(stepHasPerm(path.steps[0], "load_policy"));
}

void test_custom_start_and_target_sets() {
    sepgate::GateOptions options;
    options.startDomains = {"httpd_cgi_t"};
    options.privilegedDomains = {"init_t"};
    sepgate::GateReport report = gateText(kTwoHopEscapePolicy, options);

    const auto& paths = report.analysis.escapePaths;
    SEGATE_CHECK(paths.size() >= 1);
    if (!paths.empty()) {
        SEGATE_CHECK_STR_EQ("httpd_cgi_t", paths.front().nodes[0]);
        SEGATE_CHECK_STR_EQ("init_t", paths.front().target);
        SEGATE_CHECK_EQ(1, paths.front().hops);
    }
}

void test_relabelto_plant_and_dynamic_injection() {
    // relabelto on the entrypoint type satisfies the planting condition.
    sepgate::GateReport relabelReport = gateText(kRelabelToTransitionPolicy);
    bool foundRelabelStep = false;
    for (const sepgate::EscapeStep& step : relabelReport.analysis.escalationSteps) {
        if (step.mechanism == "write-transition" && step.from == "httpd_t" &&
            step.to == "httpd_relabel_domain_t" && step.fileType == "bin_exec_t") {
            foundRelabelStep = true;
            SEGATE_CHECK(stepHasPerm(step, "relabelto"));
            SEGATE_CHECK(stepHasPerm(step, "transition"));
            SEGATE_CHECK(stepHasPerm(step, "entrypoint"));
        }
    }
    SEGATE_CHECK(foundRelabelStep);

    // setcurrent + dyntransition produce an injection edge and a path to
    // the default privileged target unconfined_t.
    sepgate::GateReport dynamicReport = gateText(kDynamicInjectionPolicy);
    SEGATE_CHECK(!dynamicReport.passed);
    const auto& paths = dynamicReport.analysis.escapePaths;
    SEGATE_CHECK(paths.size() >= 1);
    if (!paths.empty()) {
        const sepgate::EscapePath& path = paths.front();
        SEGATE_CHECK_STR_EQ("container_t", path.nodes[0]);
        SEGATE_CHECK_STR_EQ("unconfined_t", path.nodes[1]);
        SEGATE_CHECK_STR_EQ("process-injection", path.steps[0].mechanism);
        SEGATE_CHECK(stepHasPerm(path.steps[0], "setcurrent"));
        SEGATE_CHECK(stepHasPerm(path.steps[0], "dyntransition"));
    }
}

} // namespace sepgate_test

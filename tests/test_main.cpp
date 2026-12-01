#include "test_framework.hpp"

namespace sepgate_test {

void test_parser_and_attribute_expansion();
#ifdef SEGATE_EXAMPLES_DIR
void test_shipped_example_files_via_file_api();
#endif
void test_compliant_least_privilege_policy_passes();
void test_neverallow_violation_via_attribute_expansion();
void test_neverallow_difference_set_expansion();
void test_two_hop_write_script_transition_detected();
void test_two_hop_without_write_control_is_safe();
void test_ptrace_injection_path_detected();
void test_policy_self_modification_path_detected();
void test_custom_start_and_target_sets();
void test_relabelto_plant_and_dynamic_injection();
void test_restricted_domain_permissive_blocked();
void test_permissive_whitelist_accepts_registered_domain();
void test_permissive_whitelist_rejects_unregistered_domain();
void test_mcs_cross_tenant_isolation_audit();

} // namespace sepgate_test

int main() {
    using namespace sepgate_test;

    runTest("parser_and_attribute_expansion", test_parser_and_attribute_expansion);
#ifdef SEGATE_EXAMPLES_DIR
    runTest("shipped_example_files_via_file_api",
            test_shipped_example_files_via_file_api);
#endif
    runTest("compliant_least_privilege_passes",
            test_compliant_least_privilege_policy_passes);
    runTest("neverallow_attribute_indirect_violation",
            test_neverallow_violation_via_attribute_expansion);
    runTest("neverallow_difference_set_expansion",
            test_neverallow_difference_set_expansion);
    runTest("two_hop_write_script_transition_detected",
            test_two_hop_write_script_transition_detected);
    runTest("two_hop_without_write_control_is_safe",
            test_two_hop_without_write_control_is_safe);
    runTest("ptrace_injection_path_detected", test_ptrace_injection_path_detected);
    runTest("policy_self_modification_detected",
            test_policy_self_modification_path_detected);
    runTest("custom_start_and_target_sets", test_custom_start_and_target_sets);
    runTest("relabelto_plant_and_dynamic_injection",
            test_relabelto_plant_and_dynamic_injection);
    runTest("restricted_permissive_blocked", test_restricted_domain_permissive_blocked);
    runTest("permissive_whitelist_accepted",
            test_permissive_whitelist_accepts_registered_domain);
    runTest("permissive_whitelist_rejected",
            test_permissive_whitelist_rejects_unregistered_domain);
    runTest("mcs_cross_tenant_isolation_audit", test_mcs_cross_tenant_isolation_audit);

    return finishTests();
}

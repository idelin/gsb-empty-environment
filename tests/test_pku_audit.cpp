#include "pku_audit/pku_audit.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const char* expr, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using pku_audit::CallGateWhitelist;
using pku_audit::GadgetKind;
using pku_audit::PageMapping;
using pku_audit::SwitchEvent;

bool has_rule(const std::vector<pku_audit::PageAuditIssue>& issues,
              const std::string& prefix) {
    for (const auto& issue : issues) {
        if (issue.rule.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

bool has_switch_rule(const std::vector<pku_audit::SwitchIssue>& issues,
                     const std::string& prefix) {
    for (const auto& issue : issues) {
        if (issue.rule.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

// --- Scanner tests ---------------------------------------------------------

void test_compliant_call_gate_allowed() {
    // call_gate at offset 0: xor eax,eax; xor ecx,ecx; xor edx,edx; WRPKRU;
    // ret -- then untrusted payload follows.
    const std::uint8_t code[] = {
        0x31, 0xC0,              // xor eax, eax
        0x31, 0xC9,              // xor ecx, ecx
        0x31, 0xD2,              // xor edx, edx
        0x0F, 0x01, 0xEF,        // wrpkru            <- offset 6
        0xC3,                    // ret
        0x90, 0x90, 0x90, 0x90,  // untrusted padding
    };
    CallGateWhitelist whitelist;
    whitelist.add_range(0, 10);  // whole trusted stub
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.hits.size() == 1u);
    CHECK(result.hits[0].offset == 6u);
    CHECK(result.hits[0].kind == GadgetKind::Wrpkru);
    CHECK(result.hits[0].whitelisted);
    CHECK(result.clean());
}

void test_wrpkru_outside_gate_blocked() {
    const std::uint8_t code[] = {0x90, 0x0F, 0x01, 0xEF, 0xC3};
    CallGateWhitelist whitelist;  // nothing registered
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.violations.size() == 1u);
    CHECK(result.violations[0].offset == 1u);
    CHECK(!result.clean());
}

void test_misaligned_immediate_gadget_blocked() {
    // mov eax, 0xEF010F?? -- the imm32 embeds 0F 01 EF at offset 2.
    const std::uint8_t code[] = {
        0x48, 0xC7, 0xC0,        // mov rax, imm32 (sign-extended)
        0x0F, 0x01, 0xEF, 0x00,  // imm32 = 0x00EF010F
        0xC3,
    };
    CallGateWhitelist whitelist;
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.violations.size() == 1u);
    CHECK(result.violations[0].offset == 3u);
    CHECK(result.violations[0].kind == GadgetKind::Wrpkru);
}

void test_cross_instruction_gadget_blocked() {
    // Bytes of two adjacent harmless instructions spell 0F 01 EF across the
    // boundary: ... 0F | 01 EF ...
    const std::uint8_t code[] = {
        0x50,                    // push rax
        0x0F,                    // trailing byte of a bogus imm / disp
        0x01, 0xEF,              // add edi, ebp  (01 /r)
        0x58,                    // pop rax
    };
    CallGateWhitelist whitelist;
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.violations.size() == 1u);
    CHECK(result.violations[0].offset == 1u);
}

void test_xrstor_and_xrstor64_blocked() {
    const std::uint8_t code[] = {
        0x0F, 0xAE, 0x2D, 0x00, 0x00, 0x00, 0x00,  // xrstor [rip]      (/5)
        0x48, 0x0F, 0xAE, 0x6D, 0x00,              // rex.w xrstor64 [rbp]
    };
    CallGateWhitelist whitelist;
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.violations.size() == 2u);
    CHECK(result.violations[0].offset == 0u);
    CHECK(result.violations[0].kind == GadgetKind::Xrstor);
    CHECK(result.violations[1].offset == 7u);
    CHECK(result.violations[1].kind == GadgetKind::Xrstor64);
}

void test_xrstors_blocked() {
    const std::uint8_t code[] = {
        0x0F, 0xC7, 0x1D, 0x00, 0x00, 0x00, 0x00,  // xrstors [rip]     (/3)
    };
    CallGateWhitelist whitelist;
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.violations.size() == 1u);
    CHECK(result.violations[0].kind == GadgetKind::Xrstors);
}

void test_non_gadget_lookalikes_pass() {
    // 0F AE /4 (XSAVE) and 0F AE /6 (XSAVEOPT) are not audit targets;
    // 0F C7 /6 is RDRAND, not XRSTORS.
    const std::uint8_t code[] = {
        0x0F, 0xAE, 0x25, 0x00, 0x00, 0x00, 0x00,  // xsave [rip]  (/4)
        0x0F, 0xAE, 0x35, 0x00, 0x00, 0x00, 0x00,  // xsaveopt [rip] (/6)
        0x0F, 0xC7, 0xF0,                          // rdrand eax (/6)
    };
    CallGateWhitelist whitelist;
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.clean());
}

void test_whitelisted_xrstor64_gate_no_double_report() {
    // A trusted gate using XRSTOR64: the REX prefix must not produce a
    // second, non-whitelisted XRSTOR hit at the opcode byte.
    const std::uint8_t code[] = {
        0x48, 0x0F, 0xAE, 0x28,  // rex.w xrstor64 [rax]
    };
    CallGateWhitelist whitelist;
    whitelist.add_range(0, 4);
    const auto result = pku_audit::scan_executable(code, sizeof(code), whitelist);
    CHECK(result.hits.size() == 1u);
    CHECK(result.hits[0].kind == GadgetKind::Xrstor64);
    CHECK(result.clean());
}

// --- Page-table audit tests ------------------------------------------------

PageMapping make_page(std::uint64_t base, std::uint8_t perms, std::uint8_t pkey,
                      bool secret, bool privileged) {
    PageMapping page;
    page.base = base;
    page.size = 0x1000;
    page.perms = perms;
    page.pkey = pkey;
    page.secret = secret;
    page.privileged = privileged;
    return page;
}

void test_compliant_layout_passes() {
    const std::uint64_t gate = 0x400000;
    const std::vector<PageMapping> pages = {
        make_page(0x400000, pku_audit::kPermRead | pku_audit::kPermExec, 0,
                  false, true),   // trusted call-gate page: RX
        make_page(0x600000, pku_audit::kPermRead | pku_audit::kPermWrite, 3,
                  true, true),    // secret domain on PKEY 3
        make_page(0x800000, pku_audit::kPermRead | pku_audit::kPermExec, 0,
                  false, false),  // sandbox code: RX, not writable
    };
    const auto issues = pku_audit::audit_page_mappings(pages, {gate});
    CHECK(issues.empty());
}

void test_secret_domain_on_pkey0_flagged() {
    const std::vector<PageMapping> pages = {
        make_page(0x600000, pku_audit::kPermRead | pku_audit::kPermWrite, 0,
                  true, true),
    };
    const auto issues = pku_audit::audit_page_mappings(pages, {});
    CHECK(has_rule(issues, "secret-domain-default-pkey"));
}

void test_writable_call_gate_page_flagged() {
    const std::uint64_t gate = 0x400123;
    const std::vector<PageMapping> pages = {
        make_page(0x400000, pku_audit::kPermRead | pku_audit::kPermWrite |
                                pku_audit::kPermExec,
                  0, false, true),
    };
    const auto issues = pku_audit::audit_page_mappings(pages, {gate});
    CHECK(has_rule(issues, "call-gate-page-writable"));
}

void test_writable_sandbox_code_flagged() {
    const std::vector<PageMapping> pages = {
        make_page(0x800000, pku_audit::kPermRead | pku_audit::kPermWrite |
                                pku_audit::kPermExec,
                  0, false, false),
    };
    const auto issues = pku_audit::audit_page_mappings(pages, {});
    CHECK(has_rule(issues, "sandbox-code-writable"));
}

void test_pkey_out_of_range_flagged() {
    const std::vector<PageMapping> pages = {
        make_page(0x600000, pku_audit::kPermRead, 16, false, false),
    };
    const auto issues = pku_audit::audit_page_mappings(pages, {});
    CHECK(has_rule(issues, "pkey-out-of-range"));
}

// --- PKRU state-machine tests ----------------------------------------------

constexpr std::uint32_t pkru_bits(std::uint8_t pkey, bool ad, bool wd) {
    return (ad ? (1u << (2u * pkey)) : 0u) | (wd ? (1u << (2u * pkey + 1u)) : 0u);
}

void test_compliant_enter_untrusted_passes() {
    // Secret PKEY 3 fully disabled (AD=1, WD=1) before entering the sandbox.
    const std::vector<SwitchEvent> events = {
        SwitchEvent::set_pkru(pkru_bits(3, true, true)),
        SwitchEvent::enter_untrusted(),
    };
    const auto issues = pku_audit::validate_domain_switch(events, {3});
    CHECK(issues.empty());
}

void test_enter_untrusted_missing_ad_flagged() {
    // WD=1 set but AD forgotten: secret page stays readable.
    const std::vector<SwitchEvent> events = {
        SwitchEvent::set_pkru(pkru_bits(3, false, true)),
        SwitchEvent::enter_untrusted(),
    };
    const auto issues = pku_audit::validate_domain_switch(events, {3});
    CHECK(has_switch_rule(issues, "enter-untrusted-missing-ad"));
    CHECK(!has_switch_rule(issues, "enter-untrusted-missing-wd"));
}

void test_enter_untrusted_missing_both_flagged() {
    const std::vector<SwitchEvent> events = {
        SwitchEvent::enter_untrusted(),  // PKRU still 0
    };
    const auto issues = pku_audit::validate_domain_switch(events, {3, 5});
    CHECK(has_switch_rule(issues, "enter-untrusted-missing-ad"));
    CHECK(has_switch_rule(issues, "enter-untrusted-missing-wd"));
    CHECK(issues.size() == 4u);
}

void test_compliant_trusted_roundtrip_passes() {
    // Enter trusted domain, open secret PKEY 3, work, clear registers,
    // restore least privilege, return.
    const std::vector<SwitchEvent> events = {
        SwitchEvent::set_pkru(0u),  // open secret pkey 3 (caller uses AD|WD)
        SwitchEvent::clear_sensitive_registers(),
        SwitchEvent::set_pkru(pkru_bits(3, true, true)),
        SwitchEvent::return_to_caller(),
    };
    const auto issues =
        pku_audit::validate_domain_switch(events, {3}, pkru_bits(3, true, true));
    CHECK(issues.empty());
}

void test_return_without_least_privilege_flagged() {
    const std::vector<SwitchEvent> events = {
        SwitchEvent::set_pkru(0u),  // secrets open
        SwitchEvent::clear_sensitive_registers(),
        SwitchEvent::return_to_caller(),  // PKRU never restored
    };
    const auto issues =
        pku_audit::validate_domain_switch(events, {3}, pkru_bits(3, true, true));
    CHECK(has_switch_rule(issues, "return-not-least-privilege"));
    CHECK(!has_switch_rule(issues, "return-without-register-clear"));
}

void test_return_without_register_clear_flagged() {
    const std::vector<SwitchEvent> events = {
        SwitchEvent::set_pkru(0u),  // secrets open
        SwitchEvent::set_pkru(pkru_bits(3, true, true)),
        SwitchEvent::return_to_caller(),
    };
    const auto issues =
        pku_audit::validate_domain_switch(events, {3}, pkru_bits(3, true, true));
    CHECK(has_switch_rule(issues, "return-without-register-clear"));
}

}  // namespace

int main() {
    test_compliant_call_gate_allowed();
    test_wrpkru_outside_gate_blocked();
    test_misaligned_immediate_gadget_blocked();
    test_cross_instruction_gadget_blocked();
    test_xrstor_and_xrstor64_blocked();
    test_xrstors_blocked();
    test_non_gadget_lookalikes_pass();
    test_whitelisted_xrstor64_gate_no_double_report();

    test_compliant_layout_passes();
    test_secret_domain_on_pkey0_flagged();
    test_writable_call_gate_page_flagged();
    test_writable_sandbox_code_flagged();
    test_pkey_out_of_range_flagged();

    test_compliant_enter_untrusted_passes();
    test_enter_untrusted_missing_ad_flagged();
    test_enter_untrusted_missing_both_flagged();
    test_compliant_trusted_roundtrip_passes();
    test_return_without_least_privilege_flagged();
    test_return_without_register_clear_flagged();

    std::fprintf(stderr, "%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

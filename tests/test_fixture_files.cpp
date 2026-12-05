#include "test_framework.hpp"
#include "samples.hpp"

#include "udif_guard/udif_guard.hpp"

#include <fstream>
#include <string>

#ifndef DMG_GUARD_FIXTURE_DIR
#define DMG_GUARD_FIXTURE_DIR "tests/fixtures/generated"
#endif

using namespace udif_guard;
using namespace dmgtest;

TEST_CASE(generated_fixture_files_audit_matches_catalog) {
    const std::string dir = DMG_GUARD_FIXTURE_DIR;
    const auto& catalog = sample_catalog();

    for (const SampleDef& def : catalog) {
        const std::string path = dir + "/" + def.file;
        {
            std::ifstream probe(path, std::ios::binary);
            if (!probe.good()) {
                throw TestFailure(std::string("missing generated fixture: ") +
                                  path + " (run the fixture generator first)");
            }
        }

        AuditOptions options = options_profile(def.profile);
        AuditReport report = audit_file(path, options);

        const bool expect_safe = std::string(def.expectation) == "safe";
        if (report.safe != expect_safe) {
            std::printf("fixture %s: expected safe=%d got safe=%d\n",
                        def.file, expect_safe ? 1 : 0, report.safe ? 1 : 0);
            for (const Finding& f : report.findings) {
                std::printf("    [%s] %s: %s\n", severity_name(f.severity),
                            finding_code_name(f.code), f.message.c_str());
            }
        }
        CHECK_EQ(report.safe, expect_safe);

        if (std::string(def.required_code) != "-") {
            bool found = false;
            for (const Finding& f : report.findings) {
                if (std::string(finding_code_name(f.code)) ==
                    def.required_code) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                throw TestFailure(std::string("fixture ") + def.file +
                                  " did not produce code " + def.required_code);
            }
            CHECK(found);
        }
    }
}

TEST_CASE(audit_file_reports_missing_path) {
    AuditReport report =
        audit_file(std::string(DMG_GUARD_FIXTURE_DIR) +
                   "/does-not-exist-udif-guard.dmg");
    CHECK(!report.safe);
    CHECK(report.has(FindingCode::FileReadError));
}

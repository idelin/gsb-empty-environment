/* Pure-C consumer of the rme_gpt C ABI (firmware monitor style). */

#include "rme_gpt/rme_gpt_c.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check(int condition, const char* description) {
    if (condition) {
        printf("[ok] %s\n", description);
    } else {
        ++failures;
        printf("[FAIL] %s\n", description);
    }
}

static int report_contains_code(const rme_gpt_report_t* report, int code) {
    for (size_t i = 0; i < report->issue_count; ++i) {
        if (report->issues[i].code == code) return 1;
    }
    return 0;
}

int main(void) {
    printf("rme_gpt C ABI smoke test, library %s\n",
           rme_gpt_version_string());
    check(strcmp(rme_gpt_version_string(), RME_GPT_VERSION_STRING) == 0,
          "version string matches header");
    check(rme_gpt_gpi_encoding(RME_GPT_PAS_ROOT) == 0x2,
          "Root GPI encoding is 0b10");
    check(rme_gpt_gpi_encoding(RME_GPT_PAS_REALM) == 0x3,
          "Realm GPI encoding is 0b11");
    check(strcmp(rme_gpt_pas_name(RME_GPT_PAS_NON_SECURE),
                 "non-secure") == 0,
          "PAS name helper");

    rme_gpt_verifier_t* verifier =
        rme_gpt_verifier_create(4096, (uint64_t)1 << 30,
                                (uint64_t)4 << 30);
    check(verifier != NULL, "verifier created with 4K/1G/4G geometry");

    check(rme_gpt_verifier_create(8192, (uint64_t)1 << 30,
                                   (uint64_t)4 << 30) == NULL,
          "unsupported granule size rejected");
    check(rme_gpt_verifier_create(4096, (uint64_t)1 << 30, 1024) == NULL,
          "PPS smaller than L0 region rejected");

    /* Valid disjoint configuration. */
    rme_gpt_mapping_t good[2] = {
        {0x80000000ULL, 0x1000000ULL, RME_GPT_PAS_SECURE,
         RME_GPT_LEVEL_L1_PAGE, RME_GPT_MEM_NORMAL, RME_GPT_ACCESS_READ_WRITE,
         1, 1, "secure"},
        {0x81000000ULL, 0x1000000ULL, RME_GPT_PAS_REALM,
         RME_GPT_LEVEL_L1_PAGE, RME_GPT_MEM_NORMAL, RME_GPT_ACCESS_READ_WRITE,
         1, 1, "realm"},
    };
    rme_gpt_report_t good_report;
    memset(&good_report, 0, sizeof(good_report));
    rme_gpt_status_t status =
        rme_gpt_verify_mappings(verifier, good, 2, &good_report);
    check(status == RME_GPT_STATUS_OK, "valid verification call returns OK");
    check(good_report.ok == 1, "disjoint Secure/Realm maps pass");
    rme_gpt_report_free(&good_report);

    /* Illegal overlap: Realm granule inside Secure region. */
    rme_gpt_mapping_t bad[2] = {
        {0x80000000ULL, 0x1000000ULL, RME_GPT_PAS_SECURE,
         RME_GPT_LEVEL_L1_PAGE, RME_GPT_MEM_NORMAL, RME_GPT_ACCESS_READ_WRITE,
         1, 1, "secure"},
        {0x80001000ULL, 0x1000ULL, RME_GPT_PAS_REALM,
         RME_GPT_LEVEL_L1_PAGE, RME_GPT_MEM_NORMAL, RME_GPT_ACCESS_READ_WRITE,
         1, 1, "realm-alias"},
    };
    rme_gpt_report_t bad_report;
    memset(&bad_report, 0, sizeof(bad_report));
    status = rme_gpt_verify_mappings(verifier, bad, 2, &bad_report);
    check(status == RME_GPT_STATUS_OK, "overlap verification call runs");
    check(bad_report.ok == 0, "overlapping domains blocked");
    check(bad_report.issue_count >= 1, "issues reported");
    check(report_contains_code(&bad_report, RME_GPT_CODE_DOMAIN_OVERLAP),
          "domain-overlap code present");
    check(bad_report.issues[0].message[0] != '\0', "message populated");
    rme_gpt_report_free(&bad_report);

    /* Cross-level alias via L0 block + L1 page. */
    rme_gpt_mapping_t cross[2] = {
        {0x00000000ULL, 0x40000000ULL, RME_GPT_PAS_ROOT,
         RME_GPT_LEVEL_L0_BLOCK, RME_GPT_MEM_NORMAL,
         RME_GPT_ACCESS_READ_WRITE, 1, 1, "root-block"},
        {0x00100000ULL, 0x1000ULL, RME_GPT_PAS_REALM,
         RME_GPT_LEVEL_L1_PAGE, RME_GPT_MEM_NORMAL,
         RME_GPT_ACCESS_READ_WRITE, 1, 1, "realm-page"},
    };
    rme_gpt_report_t cross_report;
    memset(&cross_report, 0, sizeof(cross_report));
    rme_gpt_verify_mappings(verifier, cross, 2, &cross_report);
    check(cross_report.ok == 0, "cross-level alias blocked via C ABI");
    check(report_contains_code(&cross_report,
                               RME_GPT_CODE_CROSS_LEVEL_ALIAS),
          "cross-level-alias code present via C ABI");
    rme_gpt_report_free(&cross_report);

    /* ABI misuse returns EINVAL. */
    check(rme_gpt_verify_mappings(NULL, good, 2, &good_report) ==
          RME_GPT_STATUS_EINVAL,
          "null verifier rejected");
    rme_gpt_report_free(&good_report);

    rme_gpt_verifier_destroy(verifier);
    printf("\nC ABI smoke: %s (%d failure(s))\n",
           failures == 0 ? "OK" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}

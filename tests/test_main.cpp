#include <cstdio>

#include "test_framework.h"

namespace tpmattest_test {

void groupSha256KnownAnswers();
void groupSha384KnownAnswers();
void groupHappyPathReplay();
void groupStartupLocalitySemantics();
void groupSeparatorPolicy();
void groupPlaintextDigestVerification();
void groupSpecIdValidation();
void groupEvent2StructureAndTamper();
void groupQuoteComparison();
void groupSingleBankAndPolicyOverride();

}  // namespace tpmattest_test

int main() {
    using namespace tpmattest_test;

    RUN_GROUP(groupSha256KnownAnswers);
    RUN_GROUP(groupSha384KnownAnswers);
    RUN_GROUP(groupHappyPathReplay);
    RUN_GROUP(groupStartupLocalitySemantics);
    RUN_GROUP(groupSeparatorPolicy);
    RUN_GROUP(groupPlaintextDigestVerification);
    RUN_GROUP(groupSpecIdValidation);
    RUN_GROUP(groupEvent2StructureAndTamper);
    RUN_GROUP(groupQuoteComparison);
    RUN_GROUP(groupSingleBankAndPolicyOverride);

    std::printf("\n%d checks, %d failures\n", state().checks, state().failures);
    return state().failures == 0 ? 0 : 1;
}

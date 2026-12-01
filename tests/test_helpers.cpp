#include "test_helpers.hpp"

namespace sepgate_test {

const sepgate::Finding* findFinding(const sepgate::GateReport& report,
                                   const std::string& code) {
    for (const sepgate::Finding& finding : report.findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

bool hasCode(const sepgate::GateReport& report, const std::string& code) {
    return findFinding(report, code) != nullptr;
}

int countCode(const sepgate::GateReport& report, const std::string& code) {
    int count = 0;
    for (const sepgate::Finding& finding : report.findings) {
        if (finding.code == code) {
            ++count;
        }
    }
    return count;
}

sepgate::GateReport gateText(const std::string& text, sepgate::GateOptions options) {
    return sepgate::runGateText(text, "<unit-test>", options);
}

} // namespace sepgate_test

#pragma once

#include "sepolicy_gate/gate.h"

#include <string>

namespace sepgate_test {

const sepgate::Finding* findFinding(const sepgate::GateReport& report,
                                   const std::string& code);

bool hasCode(const sepgate::GateReport& report, const std::string& code);

int countCode(const sepgate::GateReport& report, const std::string& code);

sepgate::GateReport gateText(const std::string& text,
                             sepgate::GateOptions options = {});

} // namespace sepgate_test

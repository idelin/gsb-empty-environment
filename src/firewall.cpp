#include "knx_firewall/firewall.hpp"

namespace knxfw {

KnxFirewall::KnxFirewall(CcmVerifyDecryptCallback ccmCallback,
                         std::size_t replayToleranceWindow)
    : ccmCallback_(std::move(ccmCallback)),
      replayGuard_(replayToleranceWindow) {}

KnxFirewall::KnxFirewall(CcmVerifyDecryptCallback ccmCallback,
                         SecurityPolicy policy,
                         std::size_t replayToleranceWindow)
    : ccmCallback_(std::move(ccmCallback)),
      replayGuard_(replayToleranceWindow),
      policy_(std::move(policy)),
      policyAttached_(true) {}

void KnxFirewall::attachPolicy(SecurityPolicy policy) {
    policy_ = std::move(policy);
    policyAttached_ = true;
}

SecurityPolicy& KnxFirewall::policy() {
    return policy_;
}

const SecurityPolicy& KnxFirewall::policy() const {
    return policy_;
}

bool KnxFirewall::hasPolicy() const {
    return policyAttached_;
}

ReplayGuard& KnxFirewall::replayGuard() {
    return replayGuard_;
}

const ReplayGuard& KnxFirewall::replayGuard() const {
    return replayGuard_;
}

ErrorCode KnxFirewall::unwrap(ByteView frame,
                              ParsedSecureWrapper& outWrapper,
                              ByteVector& outPlaintext) {
    return verifySecureWrapper(frame, ccmCallback_, replayGuard_, outWrapper,
                               outPlaintext);
}

InspectionReport KnxFirewall::inspect(ByteView frame) {
    InspectionReport report;

    ErrorCode wrapperError =
        unwrap(frame, report.wrapper, report.plaintext);
    if (wrapperError != ErrorCode::Ok) {
        report.error = wrapperError;
        report.errorDetail = errorCodeDescription(wrapperError);
        return report;
    }

    CemiParseResult cemiResult = parseCemiFrame(report.plaintext);
    if (cemiResult.error != ErrorCode::Ok) {
        report.error = cemiResult.error;
        report.errorDetail = errorCodeDescription(cemiResult.error);
        return report;
    }
    report.cemi = std::move(cemiResult.frame);

    if (policyAttached_) {
        // L_Data.req / L_Data.ind frames addressed to a group represent group
        // write/command traffic in this firewall model.
        const bool writeRequest =
            report.cemi.messageCode == kCemiMessageCodeLDataReq ||
            report.cemi.messageCode == kCemiMessageCodeLDataInd;

        report.decision = policy_.authorize(
            serialNumberValue(report.wrapper.fields.serial),
            report.cemi.sourceAddress,
            report.cemi.destinationAddress,
            SecurityLevel::Encrypted,  // verified AES-128-CCM wrapper
            writeRequest);
        report.policyEvaluated = true;

        if (!report.decision.allowed) {
            report.error = report.decision.reason;
            report.errorDetail = report.decision.detail;
        }
    }

    return report;
}

}  // namespace knxfw

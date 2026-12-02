#include "ft_wlc/verifier.hpp"

#include <algorithm>

namespace ft_wlc {

namespace {

bool containsPmkid(const RsneInfo& rsne, const Bytes& expected) {
    return std::any_of(rsne.pmkids.begin(), rsne.pmkids.end(),
                        [&](const Bytes& pmkid) { return pmkid == expected; });
}

}  // namespace

int ftMessageStageIndex(FtMessageKind kind) {
    switch (kind) {
        case FtMessageKind::AuthRequest: return 0;
        case FtMessageKind::AuthResponse: return 1;
        case FtMessageKind::ReassociationRequest: return 2;
        case FtMessageKind::ReassociationResponse: return 3;
    }
    return 0;
}

FtRoamingVerifier::FtRoamingVerifier(FtVerifierConfig config)
    : config_(std::move(config)), engine_(config_.hmac) {}

Status FtRoamingVerifier::process(const FtFrameInput& input,
                                 FtVerificationReport& report) {
    report = FtVerificationReport{};
    FtFrameInput effective = input;
    MgmtFrameInfo parsedFrame;

    if (!input.rawFrame.empty()) {
        Status frameStatus = parseManagementFrame(input.rawFrame, parsedFrame);
        if (!frameStatus) return frameStatus;
        MacAddress staMac;
        MacAddress targetBssid;
        Status endpoints = ftEndpointsFromFrame(parsedFrame, staMac, targetBssid);
        if (!endpoints) return endpoints;
        effective.kind = ftMessageKindFromFrame(parsedFrame);
        effective.staMac = staMac;
        effective.targetBssid = targetBssid;
        effective.ieSequence = parsedFrame.ieSequence;
    }

    if (effective.ieSequence.empty()) {
        return failStatus(ErrorCode::InvalidArgument, "No IE sequence or raw management frame supplied");
    }

    Status status = parseIeSequence(effective.ieSequence, report.sequence);
    if (!status) return status;
    status = parseFtElements(report.sequence, report.elements);
    if (!status) return status;

    if (config_.requireKhIds) {
        if (report.elements.ftie.r0khId() == nullptr) {
            return failStatus(ErrorCode::MissingFtie, "FTIE missing required R0KH-ID sub-element");
        }
        if (report.elements.ftie.r1khId() == nullptr) {
            return failStatus(ErrorCode::MissingFtie, "FTIE missing required R1KH-ID sub-element");
        }
    }

    status = validateMicElementCount(report.elements.ftie, effective.ricIes);
    if (!status) return status;

    report.identity = identityFromElements(effective.kind, effective.staMac,
                                           effective.targetBssid, report.elements);
    const FtSession* currentSession = nullptr;
    status = table_.inspect(report.identity, currentSession);
    if (!status) return status;

    FtDomainBinding binding;
    binding.rootKey = config_.rootKey;
    if (!config_.ssid.empty()) {
        binding.ssid = config_.ssid;
    } else if (const Ie* ssidIe = findIe(report.sequence, kIeIdSsid)) {
        binding.ssid = ssidIe->payload;
    }
    binding.mdid = report.elements.mdie.mdid;
    if (const Bytes* value = report.elements.ftie.r0khId()) binding.r0khId = *value;
    if (const Bytes* value = report.elements.ftie.r1khId()) binding.r1khId = *value;
    binding.staMac = effective.staMac;
    binding.apMac = effective.targetBssid;
    binding.snonce = report.elements.ftie.snonce;
    binding.anonce = report.elements.ftie.anonce;
    binding.ptkLength = config_.ptkLength;

    status = engine_.deriveAll(binding, report.keys);
    if (!status) return status;

    if (config_.verifyPmkNameBinding) {
        const Bytes& expectedName = effective.kind == FtMessageKind::AuthRequest
                                        ? report.keys.pmkr0Name
                                        : report.keys.pmkr1Name;
        if (!containsPmkid(report.elements.rsne, expectedName)) {
            return failStatus(ErrorCode::KeyNameBindingMismatch,
                              "RSNE PMKID does not match PMKR0Name/PMKR1Name bound to MDID/KH/MAC");
        }
        report.pmkNameVerified = true;
    }

    if (config_.verifyMic) {
        Byte sequence = effective.micTransactionSequence;
        if (sequence == 0) {
            sequence = ftMicSequenceForStage(ftMessageStageIndex(effective.kind));
        }
        FtMicInput micInput;
        micInput.sta = effective.staMac;
        micInput.ap = effective.targetBssid;
        micInput.transactionSequence = sequence;
        micInput.rsneIe = ByteView(report.elements.rsneIe->raw);
        micInput.mdieIe = ByteView(report.elements.mdieIe->raw);
        micInput.ftieIe = ByteView(report.elements.ftieIe->raw);
        micInput.ricIes = effective.ricIes;

        status = verifyFtMic(config_.micAlgorithm, ByteView(report.keys.kck), micInput,
                             ByteView(report.elements.ftie.mic));
        if (!status) return status;
        report.micVerified = true;
    }

    status = table_.commit(report.identity);
    if (!status) return status;
    const FtSession* session =
        table_.find(FtSessionKey{report.identity.staMac, report.identity.targetBssid});
    report.stageAfter = session == nullptr ? FtHandshakeStage::Idle : session->stage;
    return okStatus();
}

}  // namespace ft_wlc

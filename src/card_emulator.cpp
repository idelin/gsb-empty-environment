#include "calypso/card_emulator.hpp"

#include <utility>

#include "calypso/apdu.hpp"
#include "calypso/diversification.hpp"
#include "calypso/crypto.hpp"

namespace calypso {

namespace {

Bytes keyToBytes(const Key16& key) {
    return Bytes(key.begin(), key.end());
}

}  // namespace

CalypsoCardEmulator::CalypsoCardEmulator(CardEmulatorConfig config)
    : config_(std::move(config)), committed_store_(std::move(config_.store)) {}

Bytes CalypsoCardEmulator::transceive(const Bytes& command_apdu) {
    last_command_ = command_apdu;

    CommandApdu command;
    try {
        command = CommandApdu::decode(command_apdu);
    } catch (const CalypsoError&) {
        last_response_ = errorResponse(Sw::kWrongLength);
        return last_response_;
    }

    Bytes response;
    try {
        switch (command.ins) {
            case Ins::kOpenSecureSession:
                response = handleOpen(command, command_apdu);
                break;
            case Ins::kCloseSecureSession:
                response = handleClose(command, command_apdu);
                break;
            case Ins::kAbortSecureSession:
                response = handleAbort(command);
                break;
            default:
                response = handleRecord(command, command_apdu);
                break;
        }
    } catch (const CalypsoError& error) {
        const std::uint16_t sw = error.statusWord().value_or(Sw::kDataInvalid);
        response = errorResponse(sw);
    } catch (const std::exception&) {
        response = errorResponse(Sw::kDataInvalid);
    }

    last_response_ = response;
    return response;
}

Bytes CalypsoCardEmulator::handleOpen(const CommandApdu& command, const Bytes& raw_frame) {
    if (session_open_) return errorResponse(Sw::kSecurityStatusNotSatisfied);
    if (command.data.size() != 8) return errorResponse(Sw::kWrongLength);

    const Byte response_kif = config_.reported_kif.value_or(command.p1);
    const Byte response_kvc = config_.reported_kvc.value_or(command.p2);

    Bytes card_challenge;
    if (config_.challenge_rng) {
        card_challenge = config_.challenge_rng(8);
    } else {
        card_challenge = randomBytes(8);
    }
    if (card_challenge.size() != 8) {
        throw CalypsoError(ErrorCode::CryptoError, "card challenge RNG returned an invalid length");
    }

    const Bytes prefix = buildOpenResponsePrefix(card_challenge, response_kif, response_kvc);
    const Key16 open_mac = computeOpenSessionMac(config_.card_key, raw_frame, prefix);
    Bytes response_data = prefix;
    const Bytes mac_bytes = keyToBytes(open_mac);
    response_data.insert(response_data.end(), mac_bytes.begin(), mac_bytes.end());

    const Bytes response_frame = ResponseApdu{response_data, Sw::kOk}.encode();

    replay_guard_.checkOpenNonce(config_.serial, card_challenge, command.data);

    const Key16 session_key =
        deriveSessionKey(config_.card_key, card_challenge, command.data, command.p1, command.p2);
    session_key_ = session_key;
    ratchet_ = std::make_unique<SessionRatchet>(
        session_key_, concatBytes({raw_frame, response_frame}));
    staged_store_ = committed_store_;
    pending_mutations_.clear();
    session_open_ = true;
    return response_frame;
}

Bytes CalypsoCardEmulator::handleRecord(const CommandApdu& command, const Bytes& raw_frame) {
    if (!session_open_ || ratchet_ == nullptr) {
        return errorResponse(Sw::kSecurityStatusNotSatisfied);
    }

    ResponseApdu response;
    try {
        switch (command.ins) {
            case Ins::kReadRecord: {
                Bytes data = committed_store_.readRecord(command.p2, command.p1);
                if (command.le.has_value() && data.size() > *command.le) {
                    data.resize(*command.le);
                }
                response = ResponseApdu{std::move(data), Sw::kOk};
                break;
            }
            case Ins::kUpdateRecord: {
                RecordMutation mutation;
                mutation.operation = RecordOperation::Update;
                mutation.file_id = command.p2;
                mutation.record_number = command.p1;
                mutation.payload = command.data;
                staged_store_.applyMutation(mutation);
                pending_mutations_.push_back(std::move(mutation));
                response = ResponseApdu{{}, Sw::kOk};
                break;
            }
            case Ins::kAppendRecord: {
                RecordMutation mutation;
                mutation.operation = RecordOperation::Append;
                mutation.file_id = command.p2;
                mutation.record_number = command.p1;
                mutation.payload = command.data;
                staged_store_.applyMutation(mutation);
                pending_mutations_.push_back(std::move(mutation));
                response = ResponseApdu{{}, Sw::kOk};
                break;
            }
            case Ins::kDecreaseRecord: {
                if (command.data.size() != 4) {
                    throw CalypsoError(ErrorCode::LengthMismatch,
                                       "Decrease Record amount must be 4 bytes", Sw::kDataInvalid);
                }
                RecordMutation mutation;
                mutation.operation = RecordOperation::Decrease;
                mutation.file_id = command.p2;
                mutation.record_number = command.p1;
                mutation.payload = command.data;
                mutation.amount = readBeU32(command.data.data());
                staged_store_.applyMutation(mutation);
                pending_mutations_.push_back(std::move(mutation));
                response = ResponseApdu{{}, Sw::kOk};
                break;
            }
            default:
                response = ResponseApdu{{}, Sw::kInstructionNotSupported};
                break;
        }
    } catch (const CalypsoError& error) {
        response = ResponseApdu{{}, error.statusWord().value_or(Sw::kConditionsNotSatisfied)};
    }

    const Bytes response_frame = response.encode();
    ratchet_->observeExchange(raw_frame, response_frame);
    return response_frame;
}

Bytes CalypsoCardEmulator::handleAbort(const CommandApdu&) {
    if (!session_open_) return errorResponse(Sw::kSecurityStatusNotSatisfied);
    rollbackStagedTransaction();
    return ResponseApdu{{}, Sw::kOk}.encode();
}

Bytes CalypsoCardEmulator::handleClose(const CommandApdu& command, const Bytes& raw_frame) {
    if (!session_open_ || ratchet_ == nullptr) {
        return errorResponse(Sw::kSecurityStatusNotSatisfied);
    }
    if (command.data.size() != 16) {
        rollbackStagedTransaction();
        return errorResponse(Sw::kWrongLength);
    }

    Key16 supplied_sam_mac{};
    std::copy(command.data.begin(), command.data.end(), supplied_sam_mac.begin());

    if (replay_guard_.containsCloseMac(command.data)) {
        rollbackStagedTransaction();
        return errorResponse(Sw::kSecurityStatusNotSatisfied);
    }
    if (!ratchet_->verifySamCloseMac(supplied_sam_mac, command.cla, command.ins,
                                     command.p1, command.p2)) {
        rollbackStagedTransaction();
        return errorResponse(Sw::kSecurityStatusNotSatisfied);
    }

    const Key16 card_mac = ratchet_->cardCloseMac(supplied_sam_mac, raw_frame);
    replay_guard_.checkCloseMac(command.data);

    committed_store_ = std::move(staged_store_);
    pending_mutations_.clear();

    const Bytes card_mac_bytes = keyToBytes(card_mac);
    const Bytes response_frame = ResponseApdu{card_mac_bytes, Sw::kOk}.encode();
    destroySessionCrypto();
    session_open_ = false;
    return response_frame;
}

Bytes CalypsoCardEmulator::errorResponse(std::uint16_t sw) const {
    return ResponseApdu{{}, sw}.encode();
}

void CalypsoCardEmulator::rollbackStagedTransaction() {
    staged_store_ = committed_store_;
    pending_mutations_.clear();
    destroySessionCrypto();
    session_open_ = false;
}

void CalypsoCardEmulator::destroySessionCrypto() {
    secureWipe(session_key_);
    ratchet_.reset();
}

}  // namespace calypso

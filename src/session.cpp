#include "calypso/session.hpp"

#include <utility>

#include "calypso/apdu.hpp"
#include "calypso/diversification.hpp"
#include "calypso/crypto.hpp"

namespace calypso {

namespace {

struct KeyWipeGuard {
    Key16& key;
    ~KeyWipeGuard() { secureWipe(key); }
};

Bytes keyBytes(const Key16& key) {
    return Bytes(key.begin(), key.end());
}

}  // namespace

const char* toString(SessionState state) {
    switch (state) {
        case SessionState::Idle: return "idle";
        case SessionState::Open: return "open";
        case SessionState::Closing: return "closing";
        case SessionState::Committed: return "committed";
        case SessionState::RolledBack: return "rolled-back";
        case SessionState::Failed: return "failed";
    }
    return "unknown";
}

SecureSession::SecureSession(SamCredentials credentials, ReplayGuard* replay_guard,
                            RngFunction rng)
    : credentials_(std::move(credentials)), replay_guard_(replay_guard), rng_(std::move(rng)) {}

SecureSession::~SecureSession() {
    destroyCrypto();
    transaction_buffer_.rollback();
}

OpenSessionResult SecureSession::open(IApduTransport& transport,
                                      const OpenSessionOptions& options) {
    if (state_ != SessionState::Idle) {
        throw CalypsoError(ErrorCode::SessionNotOpen, "SecureSession can be opened only once");
    }
    if (options.card_serial.size() != 8) {
        throw CalypsoError(ErrorCode::InvalidArgument, "card serial must be 8 bytes");
    }

    const Byte kif = options.kif.value_or(credentials_.default_kif);
    const Byte kvc = options.kvc.value_or(credentials_.default_kvc);

    Bytes sam_challenge = options.sam_challenge;
    if (sam_challenge.empty()) {
        sam_challenge = rng_ ? rng_(8) : randomBytes(8);
    }
    if (sam_challenge.size() != 8) {
        throw CalypsoError(ErrorCode::InvalidArgument, "SAM challenge must be 8 bytes");
    }

    Key16 card_key = diversifyCardKey(credentials_.master_key, options.card_serial);
    KeyWipeGuard card_key_wipe{card_key};

    CommandApdu open_command;
    open_command.cla = kClaCalypso;
    open_command.ins = Ins::kOpenSecureSession;
    open_command.p1 = kif;
    open_command.p2 = kvc;
    open_command.data = sam_challenge;
    open_command.le = 26;
    const Bytes open_frame = open_command.encode();

    Bytes response_frame;
    try {
        response_frame = transport.transceive(open_frame);
    } catch (const CalypsoError&) {
        state_ = SessionState::Failed;
        throw;
    } catch (const std::exception& exception) {
        state_ = SessionState::Failed;
        throw CalypsoError(ErrorCode::TransportError,
                           std::string("Open Secure Session transport failed: ") + exception.what());
    }

    ResponseApdu open_response;
    try {
        open_response = ResponseApdu::decode(response_frame);
    } catch (const CalypsoError&) {
        state_ = SessionState::Failed;
        throw;
    }
    if (!open_response.success()) {
        state_ = SessionState::Failed;
        throw CalypsoError(ErrorCode::BadStatusWord,
                           "Open Secure Session returned SW=" +
                               hexEncode({static_cast<Byte>(open_response.sw >> 8),
                                          static_cast<Byte>(open_response.sw & 0xFF)}),
                           open_response.sw);
    }
    if (open_response.data.size() != 26) {
        state_ = SessionState::Failed;
        throw CalypsoError(ErrorCode::TruncatedApdu,
                           "Open Secure Session response must contain 26 data bytes");
    }

    Bytes card_challenge = Bytes(open_response.data.begin(), open_response.data.begin() + 8);
    const Byte returned_kif = open_response.data[8];
    const Byte returned_kvc = open_response.data[9];
    const Bytes response_prefix(open_response.data.begin(), open_response.data.begin() + 10);
    Key16 supplied_open_mac{};
    std::copy(open_response.data.begin() + 10, open_response.data.end(),
              supplied_open_mac.begin());

    if (returned_kif != kif || returned_kvc != kvc) {
        sendAbortQuietly(transport);
        state_ = SessionState::RolledBack;
        throw CalypsoError(ErrorCode::KeyDowngrade,
                           "KIF/KVC mismatch or downgrade in Open Secure Session response");
    }

    const Key16 expected_open_mac =
        computeOpenSessionMac(card_key, open_frame, response_prefix);
    if (!constantTimeEqual(supplied_open_mac, expected_open_mac)) {
        sendAbortQuietly(transport);
        state_ = SessionState::RolledBack;
        throw CalypsoError(ErrorCode::AuthenticationFailed,
                           "Open Secure Session authentication MAC mismatch");
    }

    if (replay_guard_ != nullptr) {
        try {
            replay_guard_->checkOpenNonce(options.card_serial, card_challenge, sam_challenge);
        } catch (const CalypsoError&) {
            sendAbortQuietly(transport);
            state_ = SessionState::RolledBack;
            throw;
        }
    }

    Key16 session_key = deriveSessionKey(card_key, card_challenge, sam_challenge, kif, kvc);
    session_key_ = session_key;
    secureWipe(session_key);
    key_present_ = true;

    ratchet_ = std::make_unique<SessionRatchet>(
        session_key_, concatBytes({open_frame, response_frame}));
    session_info_ = {options.card_serial, card_challenge, sam_challenge, kif, kvc};
    state_ = SessionState::Open;

    return OpenSessionResult{card_challenge, kif, kvc, ratchet_->chainHex()};
}

Bytes SecureSession::readRecord(IApduTransport& transport, Byte file_id, Byte record_number,
                               std::size_t expected_length) {
    return executeRecord(transport, RecordOperation::Read, Ins::kReadRecord,
                         record_number, file_id, Bytes{}, expected_length);
}

Bytes SecureSession::updateRecord(IApduTransport& transport, Byte file_id, Byte record_number,
                                 const Bytes& record_data) {
    return executeRecord(transport, RecordOperation::Update, Ins::kUpdateRecord,
                         record_number, file_id, record_data, std::nullopt);
}

Bytes SecureSession::appendRecord(IApduTransport& transport, Byte file_id,
                                  const Bytes& record_data) {
    return executeRecord(transport, RecordOperation::Append, Ins::kAppendRecord,
                         0x00, file_id, record_data, std::nullopt);
}

Bytes SecureSession::decreaseRecord(IApduTransport& transport, Byte file_id,
                                     Byte record_number, std::uint32_t amount) {
    const Bytes amount_data = beU32(amount);
    return executeRecord(transport, RecordOperation::Decrease, Ins::kDecreaseRecord,
                         record_number, file_id, amount_data, std::nullopt, amount);
}

CloseSessionResult SecureSession::close(IApduTransport& transport) {
    if (state_ != SessionState::Open || ratchet_ == nullptr) {
        throw CalypsoError(ErrorCode::SessionNotOpen, "cannot close a session that is not open");
    }
    state_ = SessionState::Closing;

    const Key16 sam_mac = ratchet_->samCloseMac(kClaCalypso, Ins::kCloseSecureSession, 0x00, 0x00);
    if (replay_guard_ != nullptr) {
        try {
            replay_guard_->checkCloseMac(keyBytes(sam_mac));
        } catch (const CalypsoError&) {
            rollbackLocally();
            throw;
        }
    }

    CommandApdu close_command;
    close_command.cla = kClaCalypso;
    close_command.ins = Ins::kCloseSecureSession;
    close_command.p1 = 0x00;
    close_command.p2 = 0x00;
    close_command.data = keyBytes(sam_mac);
    const Bytes close_frame = close_command.encode();

    Bytes response_frame;
    try {
        response_frame = transport.transceive(close_frame);
    } catch (const CalypsoError&) {
        rollbackLocally();
        throw;
    } catch (const std::exception& exception) {
        rollbackLocally();
        throw CalypsoError(ErrorCode::TransportError,
                           std::string("Close Secure Session transport failed: ") + exception.what());
    }

    ResponseApdu close_response;
    try {
        close_response = ResponseApdu::decode(response_frame);
    } catch (const CalypsoError&) {
        sendAbortQuietly(transport);
        rollbackLocally();
        throw;
    }

    if (!close_response.success()) {
        sendAbortQuietly(transport);
        rollbackLocally();
        throw CalypsoError(ErrorCode::BadStatusWord,
                           "Close Secure Session rejected with SW=" +
                               hexEncode({static_cast<Byte>(close_response.sw >> 8),
                                          static_cast<Byte>(close_response.sw & 0xFF)}),
                           close_response.sw);
    }
    if (close_response.data.size() != 16) {
        sendAbortQuietly(transport);
        rollbackLocally();
        throw CalypsoError(ErrorCode::TruncatedApdu,
                           "Card Session MAC response must be exactly 16 bytes");
    }

    Key16 card_mac{};
    std::copy(close_response.data.begin(), close_response.data.end(), card_mac.begin());
    if (!ratchet_->verifyCardCloseMac(card_mac, sam_mac, close_frame)) {
        sendAbortQuietly(transport);
        rollbackLocally();
        throw CalypsoError(ErrorCode::TranscriptMismatch,
                           "Card Session MAC does not match the authenticated APDU transcript");
    }

    if (replay_guard_ != nullptr) {
        try {
            replay_guard_->checkCloseMac(close_response.data);
        } catch (const CalypsoError&) {
            rollbackLocally();
            throw;
        }
    }

    const std::uint64_t exchange_count = ratchet_->exchangeCount();
    const std::size_t write_count = transaction_buffer_.size();
    transaction_buffer_.commit();
    state_ = SessionState::Committed;

    CloseSessionResult result;
    result.card_session_mac = close_response.data;
    result.authenticated_exchange_count = exchange_count;
    result.staged_write_count = write_count;

    destroyCrypto();
    return result;
}

void SecureSession::abort(IApduTransport& transport, const std::string& reason) {
    (void)reason;
    if (state_ == SessionState::RolledBack) return;
    if (state_ != SessionState::Open && state_ != SessionState::Closing) {
        throw CalypsoError(ErrorCode::SessionNotOpen, "no active secure session to abort");
    }
    sendAbortQuietly(transport);
    rollbackLocally();
}

std::uint64_t SecureSession::authenticatedExchangeCount() const {
    return ratchet_ ? ratchet_->exchangeCount() : 0;
}

std::string SecureSession::ratchetChainHex() const {
    return ratchet_ ? ratchet_->chainHex() : std::string{};
}

Bytes SecureSession::executeRecord(IApduTransport& transport, RecordOperation operation, Byte ins,
                                   Byte p1, Byte p2, const Bytes& data,
                                   std::optional<std::size_t> expected_le, std::uint32_t amount) {
    if (state_ != SessionState::Open || ratchet_ == nullptr) {
        throw CalypsoError(ErrorCode::SessionNotOpen, "record command requires an open secure session");
    }

    CommandApdu command;
    command.cla = kClaCalypso;
    command.ins = ins;
    command.p1 = p1;
    command.p2 = p2;
    command.data = data;
    command.le = expected_le;
    const Bytes command_frame = command.encode();

    Bytes response_frame;
    try {
        response_frame = transport.transceive(command_frame);
    } catch (const CalypsoError&) {
        rollbackLocally();
        throw;
    } catch (const std::exception& exception) {
        rollbackLocally();
        throw CalypsoError(ErrorCode::TransportError,
                           std::string("record APDU transport failed: ") + exception.what());
    }

    ResponseApdu response;
    try {
        response = ResponseApdu::decode(response_frame);
    } catch (const CalypsoError&) {
        sendAbortQuietly(transport);
        rollbackLocally();
        throw;
    }

    ratchet_->observeExchange(command_frame, response_frame);

    if (!response.success()) {
        sendAbortQuietly(transport);
        rollbackLocally();
        throw CalypsoError(ErrorCode::BadStatusWord,
                           "record APDU rejected with SW=" +
                               hexEncode({static_cast<Byte>(response.sw >> 8),
                                          static_cast<Byte>(response.sw & 0xFF)}),
                           response.sw);
    }

    if (operation != RecordOperation::Read) {
        RecordMutation mutation;
        mutation.operation = operation;
        mutation.file_id = p2;
        mutation.record_number = p1;
        mutation.payload = data;
        mutation.amount = amount;
        mutation.command_wire = command_frame;
        mutation.response_wire = response_frame;
        transaction_buffer_.stage(std::move(mutation));
    }

    return response.data;
}

void SecureSession::sendAbortQuietly(IApduTransport& transport) {
    try {
        CommandApdu abort_command;
        abort_command.cla = kClaCalypso;
        abort_command.ins = Ins::kAbortSecureSession;
        const Bytes abort_frame = abort_command.encode();
        const Bytes abort_response = transport.transceive(abort_frame);
        ResponseApdu::decode(abort_response);
    } catch (const std::exception&) {
        // Abort is best-effort at the wire level; local rollback is mandatory.
    }
}

void SecureSession::rollbackLocally() {
    transaction_buffer_.rollback();
    destroyCrypto();
    state_ = SessionState::RolledBack;
}

void SecureSession::destroyCrypto() {
    if (key_present_) secureWipe(session_key_);
    key_present_ = false;
    ratchet_.reset();
}

}  // namespace calypso

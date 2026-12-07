#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "calypso/common.hpp"
#include "calypso/ratchet.hpp"
#include "calypso/replay.hpp"
#include "calypso/transaction.hpp"
#include "calypso/transport.hpp"

namespace calypso {

using RngFunction = std::function<Bytes(std::size_t length)>;

struct SamCredentials {
    Key16 master_key{};
    Byte default_kif = 0x01;
    Byte default_kvc = 0x01;
};

struct OpenSessionOptions {
    Bytes card_serial;  // Exactly 8 bytes
    std::optional<Byte> kif;
    std::optional<Byte> kvc;
    Bytes sam_challenge;  // Empty means generate 8 random bytes
};

struct OpenSessionResult {
    Bytes card_challenge;
    Byte kif = 0;
    Byte kvc = 0;
    std::string ratchet_chain_hex;
};

struct CloseSessionResult {
    Bytes card_session_mac;
    std::uint64_t authenticated_exchange_count = 0;
    std::size_t staged_write_count = 0;
};

enum class SessionState {
    Idle,
    Open,
    Closing,
    Committed,
    RolledBack,
    Failed
};

const char* toString(SessionState state);

class SecureSession {
public:
    SecureSession(SamCredentials credentials, ReplayGuard* replay_guard = nullptr,
                  RngFunction rng = {});
    ~SecureSession();

    SecureSession(const SecureSession&) = delete;
    SecureSession& operator=(const SecureSession&) = delete;

    OpenSessionResult open(IApduTransport& transport, const OpenSessionOptions& options);

    Bytes readRecord(IApduTransport& transport, Byte file_id, Byte record_number,
                     std::size_t expected_length = 32);
    Bytes updateRecord(IApduTransport& transport, Byte file_id, Byte record_number,
                       const Bytes& record_data);
    Bytes appendRecord(IApduTransport& transport, Byte file_id, const Bytes& record_data);
    Bytes decreaseRecord(IApduTransport& transport, Byte file_id, Byte record_number,
                         std::uint32_t amount);

    CloseSessionResult close(IApduTransport& transport);
    void abort(IApduTransport& transport, const std::string& reason = "operator abort");

    SessionState state() const noexcept { return state_; }
    bool active() const noexcept { return state_ == SessionState::Open; }
    const TransactionBuffer& transactions() const noexcept { return transaction_buffer_; }
    std::uint64_t authenticatedExchangeCount() const;
    std::string ratchetChainHex() const;
    bool cryptoDestroyed() const noexcept { return !key_present_ && !ratchet_; }

private:
    struct SessionInfo {
        Bytes card_serial;
        Bytes card_challenge;
        Bytes sam_challenge;
        Byte kif = 0;
        Byte kvc = 0;
    };

    Bytes executeRecord(IApduTransport& transport, RecordOperation operation, Byte ins,
                        Byte p1, Byte p2, const Bytes& data,
                        std::optional<std::size_t> expected_le,
                        std::uint32_t amount = 0);
    void sendAbortQuietly(IApduTransport& transport);
    void rollbackLocally();
    void destroyCrypto();
    void failWithStatus(const std::string& message, std::uint16_t sw);

    SamCredentials credentials_;
    ReplayGuard* replay_guard_;
    RngFunction rng_;

    Key16 session_key_{};
    bool key_present_ = false;
    std::unique_ptr<SessionRatchet> ratchet_;
    TransactionBuffer transaction_buffer_;
    SessionState state_ = SessionState::Idle;
    SessionInfo session_info_;
};

}  // namespace calypso

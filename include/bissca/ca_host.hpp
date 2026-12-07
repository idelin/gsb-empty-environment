#pragma once

#include "bissca/biss_messages.hpp"
#include "bissca/ts_packet.hpp"

#include <map>
#include <optional>
#include <set>

namespace bissca {

// Per-PID crypto schedule installed by accepted ECMs. CP is strictly monotonic
// per PID; the active even/odd control words are namespaced by PID so a CW can
// never be selected for a different PID through the data-plane API.
struct PidCryptoState {
    bool hasAcceptedCp = false;
    uint32_t lastAcceptedCp = 0; // highest CP accepted (replay ceiling)
    Bytes cwEven;
    Bytes cwOdd;
};

class KeyVault {
public:
    void upsert(uint16_t pid, uint32_t cp, Bytes cwEven, Bytes cwOdd);

    const PidCryptoState* find(uint16_t pid) const;
    PidCryptoState* findMutable(uint16_t pid);
    size_t size() const { return entries_.size(); }

    // Select the CW for a parsed TSC value (2=even, 3=odd) bound to pid.
    const Bytes& selectCw(uint16_t pid, uint8_t tsc) const;

    // Explicit binding guard used by the host and by attack tests: a control
    // word presented for (pid, parity) must be the one installed for that
    // exact PID/parity, otherwise CrossPidKey is raised.
    void assertCwBound(uint16_t pid, uint8_t parity, const Bytes& cw) const;

private:
    std::map<uint16_t, PidCryptoState> entries_;
};

struct ReceiverConfig {
    ReceiverIdentity identity;
    RsaPrivateKey rsa;
};

struct EmmAcceptance {
    uint32_t emmSeq = 0;
    Bytes esw;
};

struct EcmAcceptance {
    uint16_t pid = 0;
    uint32_t cp = 0;
};

struct PacketResult {
    uint16_t pid = 0;
    uint8_t tsc = 0;          // raw TSC of the input packet
    bool scrambled = false;   // true when TSC was 10/11 and payload descrambled
    uint8_t parity = 0;       // 0=even, 1=odd when scrambled
    uint32_t cp = 0;          // crypto period of the CW schedule used
    Bytes payload;            // plaintext payload
    Bytes packet;             // 188-byte output packet with clear TSC=00
};

// The embeddable gateway host. One instance owns the receiver identity + RSA
// private key, the current ESW session, the revocation latch and the per-PID
// CW vault. All entry points throw BissCaError with a stable ErrorCode on
// policy or crypto failure; the host application logs/alerts and drops frame.
class CaHost {
public:
    CaHost(ReceiverConfig receiver, std::vector<uint16_t> encryptedPids = {});

    void addEncryptedPid(uint16_t pid);
    bool isEncryptedPid(uint16_t pid) const;
    const std::set<uint16_t>& encryptedPids() const { return encryptedPids_; }

    // Control plane.
    EmmAcceptance processEmm(const Bytes& emm);
    EcmAcceptance processEcm(const Bytes& ecm,
                              std::optional<uint16_t> expectedPid = std::nullopt);

    // Data plane.
    PacketResult processPacket(const Bytes& packet);
    PacketResult processPacket(const ts::TsPacket& packet);

    bool hasSessionKey() const { return !esw_.empty(); }
    const Bytes& sessionEsw() const { return esw_; }
    uint32_t lastEmmSeq() const { return emmSeq_; }
    bool receiverRevoked() const { return revoked_; }
    const KeyVault& vault() const { return vault_; }
    KeyVault& vault() { return vault_; }

private:
    ReceiverConfig receiver_;
    std::set<uint16_t> encryptedPids_;
    Bytes esw_;
    uint32_t emmSeq_ = 0;
    bool revoked_ = false; // fail-closed latch once a revocation EMM is accepted-as-revoked
    KeyVault vault_;
};

} // namespace bissca

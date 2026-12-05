#pragma once

#include "mioty/common.hpp"
#include "mioty/frame.hpp"
#include "mioty/fragment.hpp"
#include "mioty/reassembly.hpp"
#include "mioty/session.hpp"

#include <map>
#include <memory>
#include <optional>

namespace mioty {

enum class LinkRole {
    BaseStation, // receives uplink, sends downlink
    Terminal,    // sends uplink, receives downlink
};

struct TerminalCredential {
    Eui64 eui{};
    std::uint16_t shortAddress = 0;
    Bytes key; // 16-byte AES-128 key provisioned for the terminal
};

struct LinkConfig {
    LinkRole role = LinkRole::BaseStation;
    std::int64_t reassemblyTimeoutMs = 5000;

    // Terminal role identity.
    Eui64 selfEui{};
    std::uint16_t selfShortAddress = 0;
    Bytes selfKey;

    // Base station role provisioned terminal set.
    std::vector<TerminalCredential> terminals;
};

struct ReceiveOutcome {
    Error code = Error::Ok;
    FrameType type = FrameType::UplinkData;
    Direction direction = Direction::Uplink;
    Eui64 eui{};
    std::uint16_t shortAddress = 0;
    std::uint32_t counter = 0;
    bool reattachRequired = false;
    ReasmStatus reasmStatus = ReasmStatus::Accepted;
    std::optional<ReassembledMessage> message;

    bool ok() const { return code == Error::Ok; }
};

// Top-level secure frame component for one side of an MIOTY link.
//
// Ingress ordering guarantees atomic rollback: wire parsing and CMAC
// verification are stateless; direction, address mapping, FSM and replay
// window checks all complete before any session/reassembly state is committed.
// CMAC failure, reserved bits and cross-direction reflection therefore leave
// all session state untouched.
class SecureLink {
public:
    explicit SecureLink(LinkConfig config);

    LinkRole role() const { return config_.role; }

    // Base station: provision / update a terminal mapping and key.
    void addTerminal(const Eui64& eui, std::uint16_t shortAddress, Bytes key);

    TerminalSession* session(const Eui64& eui);
    const TerminalSession* session(const Eui64& eui) const;
    TerminalSession* selfSession();
    const TerminalSession* selfSession() const;

    AddressRegistry& addressRegistry() { return registry_; }
    const AddressRegistry& addressRegistry() const { return registry_; }

    ReassemblyEngine& reassembly() { return reassembly_; }
    const ReassemblyEngine& reassembly() const { return reassembly_; }

    // Re-attach after counter exhaustion: install a fresh key (re-keyed
    // association), reset the replay window / send counter / FSM and discard
    // half-reassembled groups.
    Error beginReattach(const Eui64& eui, Bytes newKey);
    Error beginTerminalReattach(Bytes newKey);

    // ---- Outbound frame builders (allocate monotonic counters) ----
    Result<Bytes> buildAttachRequest();
    Result<Bytes> buildAttachAccept(const Eui64& eui);
    Result<Bytes> buildAttachReject(const Eui64& eui);
    Result<Bytes> buildDetach(const Eui64& eui);
    Result<Bytes> buildData(const Eui64& eui, const Fragment& fragment);

    // Build a data frame with an explicit counter (boundary / overflow tests).
    Result<Bytes> buildDataWithCounter(const Eui64& eui, const Fragment& fragment,
                                        std::uint32_t counter);

    // ---- Ingress ----
    ReceiveOutcome receive(const Bytes& wire, std::int64_t nowMs);

    // Purge expired reassembly groups; returns number of groups removed.
    std::size_t tick(std::int64_t nowMs);

private:
    TerminalSession* findSession(const Eui64& eui) const;
    ReceiveOutcome dispatch(TerminalSession& session, const DecodedFrame& decoded,
                            std::int64_t nowMs, ReceiveOutcome& outcome);
    static Error windowError(ReplayWindow::Decision decision);
    Result<Bytes> sealSessionFrame(TerminalSession& session, FrameType type,
                                   Direction direction, std::uint32_t counter,
                                   const Bytes& plaintext);

    LinkConfig config_;
    AddressRegistry registry_;
    ReassemblyEngine reassembly_;
    std::map<Eui64, std::unique_ptr<TerminalSession>> sessions_;
    std::unique_ptr<TerminalSession> self_;
};

} // namespace mioty

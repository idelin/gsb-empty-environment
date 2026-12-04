#pragma once

#include "tcp_ao/address.hpp"
#include "tcp_ao/mkt.hpp"
#include "tcp_ao/packet.hpp"
#include "tcp_ao/sne.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tcp_ao {

struct TcpAoSessionConfig {
    FlowTuple flow;
    IsnPair isns;
    bool enable_replay_protection = true;
    std::size_t replay_capacity = 4096;
};

struct VerifyResult {
    bool valid = false;
    TcpAoError error = TcpAoError::Ok;
    std::string detail;
    uint8_t key_id = 0;
    uint8_t rnext_key_id = 0;
    uint32_t sne = 0;
};

// Per-flow TCP-AO verifier/signer. The flow describes this endpoint as the
// local side; incoming packets are expected from remote_address/port.
class TcpAoSession {
public:
    explicit TcpAoSession(TcpAoSessionConfig config);

    bool add_mkt(MasterKeyTuple mkt);
    const MktRegistry& registry() const noexcept { return registry_; }

    void set_isns(IsnPair isns);
    const IsnPair& isns() const noexcept { return config_.isns; }
    const FlowTuple& flow() const noexcept { return config_.flow; }

    bool set_active_send_key(uint8_t key_id);
    bool rotate_active_send_key_to_rnext(uint8_t current_key_id);
    uint8_t active_send_key_id() const noexcept { return active_send_key_id_; }
    uint8_t last_received_key_id() const noexcept { return last_received_key_id_; }

    VerifyResult verify_incoming(ByteView packet, Direction direction = Direction::Receive);

    // Signs a mutable IP packet whose TCP-AO option and 12-byte MAC field are
    // already present. The session's ordered SNE state is used.
    bool sign_outgoing(std::vector<uint8_t>& packet,
                       std::optional<uint8_t> key_id = std::nullopt);

    SneTracker& send_sne_tracker() noexcept { return send_sne_; }
    SneTracker& receive_sne_tracker() noexcept { return receive_sne_; }
    ReplayGuard& replay_guard() noexcept { return replay_; }

private:
    void rebuild_key_schedules();
    const TrafficKeys* schedule_for(uint8_t key_id) const;
    VerifyResult make_verify_failure(TcpAoError error, std::string detail) const;

    TcpAoSessionConfig config_;
    MktRegistry registry_;
    std::map<uint8_t, TrafficKeys> schedules_;

    uint8_t active_send_key_id_ = 0;
    bool has_active_send_key_ = false;
    uint8_t last_received_key_id_ = 0;

    SneTracker send_sne_;
    SneTracker receive_sne_;
    ReplayGuard replay_;
};

} // namespace tcp_ao

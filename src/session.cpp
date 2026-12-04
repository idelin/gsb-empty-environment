#include "tcp_ao/session.hpp"

#include <stdexcept>
#include <utility>

namespace tcp_ao {

TcpAoSession::TcpAoSession(TcpAoSessionConfig config)
    : config_(std::move(config)), replay_(config_.replay_capacity) {
    if (config_.flow.local_address.version != 4 && config_.flow.local_address.version != 6) {
        throw std::invalid_argument("TcpAoSession requires an IPv4 or IPv6 local address");
    }
}

bool TcpAoSession::add_mkt(MasterKeyTuple mkt) {
    const uint8_t id = mkt.key_id;
    if (!registry_.add(std::move(mkt))) {
        return false;
    }
    rebuild_key_schedules();
    if (!has_active_send_key_) {
        active_send_key_id_ = id;
        has_active_send_key_ = true;
    }
    return true;
}

void TcpAoSession::set_isns(IsnPair isns) {
    config_.isns = isns;
    rebuild_key_schedules();
}

bool TcpAoSession::set_active_send_key(uint8_t key_id) {
    if (!registry_.contains(key_id)) {
        return false;
    }
    active_send_key_id_ = key_id;
    has_active_send_key_ = true;
    return true;
}

bool TcpAoSession::rotate_active_send_key_to_rnext(uint8_t current_key_id) {
    const MasterKeyTuple* current = registry_.find(current_key_id);
    if (current == nullptr || current->rnext_key_id == 0 ||
        !registry_.contains(current->rnext_key_id)) {
        return false;
    }
    return set_active_send_key(current->rnext_key_id);
}

VerifyResult TcpAoSession::make_verify_failure(TcpAoError error, std::string detail) const {
    VerifyResult result;
    result.valid = false;
    result.error = error;
    result.detail = std::move(detail);
    return result;
}

void TcpAoSession::rebuild_key_schedules() {
    schedules_.clear();
    for (const auto& entry : registry_.all()) {
        const MasterKeyTuple& mkt = entry.second;
        schedules_[mkt.key_id] =
            derive_traffic_keys(config_.flow, config_.isns, mkt.algorithm,
                                ByteView(mkt.master_key.data(), mkt.master_key.size()));
    }
}

const TrafficKeys* TcpAoSession::schedule_for(uint8_t key_id) const {
    const auto it = schedules_.find(key_id);
    return it == schedules_.end() ? nullptr : &it->second;
}

VerifyResult TcpAoSession::verify_incoming(ByteView packet, Direction direction) {
    const ParseResult parsed_result = parse_ip_tcp_packet(packet);
    if (!parsed_result.ok) {
        return make_verify_failure(parsed_result.error, parsed_result.message);
    }
    const ParsedPacket& parsed = parsed_result.packet;

    if (!parsed.has_ao) {
        return make_verify_failure(TcpAoError::MissingTcpAo, "TCP segment lacks TCP-AO");
    }
    if (parsed.ao.mac.size() != kTcpAoMacLength) {
        return make_verify_failure(TcpAoError::TcpAoMacLength,
                                   "supported TCP-AO algorithms use a 12-byte MAC");
    }

    const bool direction_matches =
        direction == Direction::Receive
            ? parsed.source_address == config_.flow.remote_address &&
              parsed.destination_address == config_.flow.local_address &&
              parsed.source_port == config_.flow.remote_port &&
              parsed.destination_port == config_.flow.local_port
            : parsed.source_address == config_.flow.local_address &&
              parsed.destination_address == config_.flow.remote_address &&
              parsed.source_port == config_.flow.local_port &&
              parsed.destination_port == config_.flow.remote_port;
    if (!direction_matches) {
        return make_verify_failure(TcpAoError::InvalidDirection,
                                    "packet tuple does not match the configured flow");
    }

    const MasterKeyTuple* mkt = registry_.find(parsed.ao.key_id);
    if (mkt == nullptr) {
        VerifyResult result = make_verify_failure(TcpAoError::NoMatchingMkt,
                                                  "no MKT for KeyID " +
                                                      std::to_string(parsed.ao.key_id));
        result.key_id = parsed.ao.key_id;
        result.rnext_key_id = parsed.ao.rnext_key_id;
        return result;
    }

    const TrafficKeys* keys = schedule_for(mkt->key_id);
    if (keys == nullptr) {
        rebuild_key_schedules();
        keys = schedule_for(mkt->key_id);
    }
    if (keys == nullptr) {
        return make_verify_failure(TcpAoError::InvalidKeyLength, "missing derived traffic keys");
    }

    const bool pure_syn = parsed.pure_syn();
    const std::vector<uint8_t>& traffic_key = select_traffic_key(*keys, direction, pure_syn);
    if (traffic_key.size() != traffic_key_length(mkt->algorithm)) {
        return make_verify_failure(TcpAoError::InvalidKeyLength, "traffic key length mismatch");
    }

    const std::vector<uint32_t> candidates =
        receive_sne_.receive_candidates(parsed.sequence_number);
    for (uint32_t sne : candidates) {
        const auto expected_mac = compute_tcp_ao_mac(
            parsed, ByteView(traffic_key.data(), traffic_key.size()), mkt->algorithm, sne,
            mkt->include_other_options);
        if (!constant_time_equal(ByteView(expected_mac.data(), expected_mac.size()),
                                 parsed.ao.mac)) {
            continue;
        }

        if (config_.enable_replay_protection &&
            replay_.check_and_record(mkt->key_id, sne, parsed.sequence_number,
                                     ByteView(expected_mac.data(), expected_mac.size()))) {
            VerifyResult result = make_verify_failure(
                TcpAoError::ReplayDetected, "repeated authenticated TCP-AO segment");
            result.key_id = parsed.ao.key_id;
            result.rnext_key_id = parsed.ao.rnext_key_id;
            result.sne = sne;
            return result;
        }

        receive_sne_.observe_verified_sne(sne);
        last_received_key_id_ = mkt->key_id;

        VerifyResult result;
        result.valid = true;
        result.error = TcpAoError::Ok;
        result.key_id = parsed.ao.key_id;
        result.rnext_key_id = parsed.ao.rnext_key_id;
        result.sne = sne;
        return result;
    }

    VerifyResult result = make_verify_failure(TcpAoError::MacMismatch,
                                              "MAC or SNE candidate did not match");
    result.key_id = parsed.ao.key_id;
    result.rnext_key_id = parsed.ao.rnext_key_id;
    return result;
}

bool TcpAoSession::sign_outgoing(std::vector<uint8_t>& packet,
                                 std::optional<uint8_t> key_id) {
    const uint8_t selected_id = key_id.value_or(active_send_key_id_);
    const MasterKeyTuple* mkt = registry_.find(selected_id);
    if (mkt == nullptr || (!has_active_send_key_ && !key_id.has_value())) {
        throw std::runtime_error("no active TCP-AO MKT for outgoing signing");
    }

    const ParseResult parsed_result = parse_ip_tcp_packet(ByteView(packet.data(), packet.size()));
    if (!parsed_result.ok) {
        throw std::runtime_error(parsed_result.message);
    }
    const ParsedPacket& parsed = parsed_result.packet;
    if (!parsed.has_ao) {
        throw std::runtime_error("outgoing packet has no TCP-AO option");
    }

    const TrafficKeys* keys = schedule_for(selected_id);
    if (keys == nullptr) {
        rebuild_key_schedules();
        keys = schedule_for(selected_id);
    }
    if (keys == nullptr) {
        throw std::runtime_error("missing traffic keys for selected MKT");
    }

    const uint32_t sne = send_sne_.next_sent_sne(parsed.sequence_number);
    const std::vector<uint8_t>& traffic_key =
        select_traffic_key(*keys, Direction::Send, parsed.pure_syn());
    sign_tcp_ao_packet_in_place(packet, ByteView(traffic_key.data(), traffic_key.size()),
                                mkt->algorithm, sne, mkt->include_other_options);
    return true;
}

} // namespace tcp_ao

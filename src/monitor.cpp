#include "gsb/mesh/monitor.hpp"

#include <algorithm>

namespace gsb::mesh {

namespace {

bool contains_address(const std::vector<std::uint16_t>& addresses,
                      std::uint16_t address) {
    return std::find(addresses.begin(), addresses.end(), address) != addresses.end();
}

PacketVerdict fail_verdict(PacketVerdict verdict,
                           MeshStatus status,
                           std::string message) {
    verdict.status = status;
    verdict.message = std::move(message);
    return verdict;
}

} // namespace

MeshMonitor::MeshMonitor(AesEcbCallback aes,
                         std::vector<SubnetConfig> subnets,
                         std::vector<DeviceKeyEntry> device_keys,
                         MonitorOptions options)
    : aes_(aes),
      device_keys_(std::move(device_keys)),
      options_(std::move(options)),
      replay_(options_.replay) {
    if (!aes_.valid()) {
        initialization_status_ = MeshStatus::AesCallbackMissing;
        return;
    }

    subnets_.reserve(subnets.size());
    for (SubnetConfig& config : subnets) {
        SubnetRuntime runtime;
        runtime.config = std::move(config);

        MeshStatus status = derive_primary_network_material(
            aes_, runtime.config.net_key, runtime.net_material);
        if (status != MeshStatus::Ok) {
            initialization_status_ = status;
            return;
        }

        runtime.app_aids.reserve(runtime.config.app_keys.size());
        for (const SubnetAppKey& app_key : runtime.config.app_keys) {
            Byte aid = 0;
            status = derive_k4_aid(aes_, app_key.key, aid);
            if (status != MeshStatus::Ok) {
                initialization_status_ = status;
                return;
            }
            runtime.app_aids.push_back(aid);
        }
        subnets_.push_back(std::move(runtime));
    }
}

MeshStatus MeshMonitor::initialization_status() const noexcept {
    return initialization_status_;
}

PacketVerdict MeshMonitor::reject(MeshStatus status, std::string message) const {
    PacketVerdict verdict;
    verdict.status = status;
    verdict.message = std::move(message);
    return verdict;
}

const AesKey* MeshMonitor::find_application_key(const SubnetRuntime& subnet,
                                                  Byte aid) const {
    for (std::size_t i = 0; i < subnet.config.app_keys.size(); ++i) {
        if (subnet.app_aids[i] == aid) {
            return &subnet.config.app_keys[i].key;
        }
    }
    return nullptr;
}

const AesKey* MeshMonitor::find_device_key(std::uint16_t source) const {
    for (const DeviceKeyEntry& entry : device_keys_) {
        if (entry.source == source) {
            return &entry.key;
        }
    }
    return nullptr;
}

PacketVerdict MeshMonitor::process(ByteSpan pdu) {
    if (initialization_status_ != MeshStatus::Ok) {
        return reject(initialization_status_, status_name(initialization_status_));
    }
    if (pdu.size() < 1) {
        return reject(MeshStatus::PduTooShort, "empty Network PDU");
    }

    const Byte nid = static_cast<Byte>(pdu[0] & 0x7Fu);
    std::vector<std::size_t> candidates;
    for (std::size_t i = 0; i < subnets_.size(); ++i) {
        if (subnets_[i].net_material.nid == nid) {
            candidates.push_back(i);
        }
    }
    if (candidates.empty()) {
        return reject(MeshStatus::UnknownNid,
                      "no configured subnet owns NID 0x" + std::to_string(nid));
    }

    PacketVerdict verdict;
    MeshStatus network_status = MeshStatus::UnknownNid;
    std::string network_message;

    for (std::size_t subnet_index : candidates) {
        const SubnetRuntime& subnet = subnets_[subnet_index];
        IvWindowPolicy policy;
        policy.current_iv_index = subnet.config.iv_index;
        policy.accept_previous_iv = subnet.config.accept_previous_iv;

        NetworkPduInfo info;
        MeshStatus status = decode_network_pdu(aes_, pdu, subnet.net_material,
                                               policy, info);
        if (status == MeshStatus::Ok) {
            verdict.status = MeshStatus::Ok;
            verdict.subnet_index = subnet_index;
            verdict.subnet_name = subnet.config.name;
            verdict.network = std::move(info);
            break;
        }

        network_status = status;
        network_message = status_name(status);
    }

    if (verdict.subnet_index == static_cast<std::size_t>(-1)) {
        return reject(network_status, network_message);
    }

    const SubnetRuntime& subnet = subnets_[verdict.subnet_index];
    const NetworkPduInfo& network = verdict.network;

    if (!subnet.config.allowed_sources.empty() &&
        !contains_address(subnet.config.allowed_sources, network.source)) {
        return fail_verdict(
            std::move(verdict), MeshStatus::SourceNotAllowed,
            "SRC 0x" + std::to_string(network.source) +
                " is not in subnet source whitelist");
    }
    if (!subnet.config.allowed_destinations.empty() &&
        !contains_address(subnet.config.allowed_destinations, network.destination)) {
        return fail_verdict(std::move(verdict),
                            MeshStatus::DestinationNotAllowed,
                            "DST is not in subnet destination whitelist");
    }

    verdict.seq_auth = SeqAuthReplayEngine::make_seq_auth(
        network.iv_index, network.sequence);
    MeshStatus replay_status = replay_.check(network.source, verdict.seq_auth);
    if (replay_status != MeshStatus::Ok) {
        return fail_verdict(std::move(verdict), replay_status,
                            "duplicate or stale SeqAuth for SRC");
    }
    replay_.accept(network.source, verdict.seq_auth);

    if (network.ctl) {
        verdict.network_control = true;
        verdict.message = "authenticated Network Control PDU";
        return verdict;
    }

    TransportHeader header;
    MeshStatus status = parse_transport_pdu(
        ByteSpan(network.transport_pdu), header);
    if (status != MeshStatus::Ok) {
        return fail_verdict(std::move(verdict), status, status_name(status));
    }
    verdict.transport.segmented = header.segmented;
    verdict.transport.application_key = header.application_key;
    verdict.transport.szmic = header.szmic;
    verdict.transport.aid = header.aid;
    verdict.transport.seq_zero = header.seq_zero;
    verdict.transport.segment_offset = header.segment_offset;
    verdict.transport.segment_last = header.segment_last;
    verdict.transport.trans_mic_length = header.trans_mic_length;

    const AesKey* transport_key = nullptr;
    if (header.application_key) {
        transport_key = find_application_key(subnet, header.aid);
        if (transport_key == nullptr) {
            return fail_verdict(std::move(verdict), MeshStatus::AppKeyNotFound,
                                "AID 0x" + std::to_string(header.aid) +
                                    " is not bound to selected subnet");
        }
    } else {
        if (header.aid != 0x00u) {
            return fail_verdict(std::move(verdict), MeshStatus::InvalidAid,
                                "Device Key AID must be zero");
        }
        transport_key = find_device_key(network.source);
        if (transport_key == nullptr) {
            return fail_verdict(std::move(verdict), MeshStatus::DevKeyNotFound,
                                "no DeviceKey registered for SRC");
        }
    }

    if (!header.segmented) {
        Nonce13 nonce = make_application_nonce(
            false, network.sequence, network.source, network.destination,
            network.iv_index);
        VerifiedAccessMessage message;
        status = verify_upper_access(aes_, *transport_key, nonce,
                                     header.payload, header.trans_mic_length,
                                     message);
        if (status != MeshStatus::Ok) {
            return fail_verdict(std::move(verdict), status, status_name(status));
        }

        message.segmented = false;
        message.application_key = header.application_key;
        message.aid = header.aid;
        message.szmic = false;
        message.seq_zero = 0;
        message.access_sequence = network.sequence;
        message.source = network.source;
        message.destination = network.destination;
        message.iv_index = network.iv_index;
        verdict.access = std::move(message);
        verdict.message = "single Transport PDU verified";
        return verdict;
    }

    const std::uint32_t first_sequence =
        (network.sequence - static_cast<std::uint32_t>(header.segment_offset)) &
        0xFFFFFFu;
    if (header.seq_zero != static_cast<std::uint16_t>(first_sequence & 0x1FFFu)) {
        return fail_verdict(std::move(verdict), MeshStatus::SeqZeroMismatch,
                            "SeqZero does not match first-segment SEQ low 13 bits");
    }

    SegmentTransactionKey segment_key;
    segment_key.source = network.source;
    segment_key.destination = network.destination;
    segment_key.application_key = header.application_key;
    segment_key.aid = header.aid;
    segment_key.seq_zero = header.seq_zero;

    Bytes assembled;
    status = reassembler_.ingest(segment_key, header, header.payload, assembled);
    if (status == MeshStatus::SegmentIncomplete) {
        const SegmentTransaction* transaction = reassembler_.find(segment_key);
        verdict.segment_pending = true;
        verdict.segments_received = transaction ? transaction->received_count : 0;
        verdict.message = "segment accepted; reassembly incomplete";
        return verdict;
    }
    if (status != MeshStatus::Ok) {
        return fail_verdict(std::move(verdict), status, status_name(status));
    }

    Nonce13 nonce = make_application_nonce(
        header.szmic, first_sequence, network.source, network.destination,
        network.iv_index);
    VerifiedAccessMessage message;
    status = verify_upper_access(aes_, *transport_key, nonce,
                                 ByteSpan(assembled), header.trans_mic_length,
                                 message);
    if (status != MeshStatus::Ok) {
        return fail_verdict(std::move(verdict), status, status_name(status));
    }

    message.segmented = true;
    message.application_key = header.application_key;
    message.aid = header.aid;
    message.szmic = header.szmic;
    message.seq_zero = header.seq_zero;
    message.access_sequence = first_sequence;
    message.source = network.source;
    message.destination = network.destination;
    message.iv_index = network.iv_index;
    verdict.access = std::move(message);
    verdict.segments_received = static_cast<std::size_t>(header.segment_last + 1);
    verdict.message = "segmented Transport PDU reassembled and TransMIC verified";
    return verdict;
}

std::vector<PacketVerdict> MeshMonitor::process_sequence(
    const std::vector<Bytes>& pdus) {
    std::vector<PacketVerdict> verdicts;
    verdicts.reserve(pdus.size());
    for (const Bytes& pdu : pdus) {
        verdicts.push_back(process(ByteSpan(pdu)));
    }
    return verdicts;
}

SeqAuthReplayEngine& MeshMonitor::replay_engine() noexcept {
    return replay_;
}

const SeqAuthReplayEngine& MeshMonitor::replay_engine() const noexcept {
    return replay_;
}

SegmentReassembler& MeshMonitor::reassembler() noexcept {
    return reassembler_;
}

const SegmentReassembler& MeshMonitor::reassembler() const noexcept {
    return reassembler_;
}

void MeshMonitor::reset_state() {
    replay_.reset();
    reassembler_.clear();
}

} // namespace gsb::mesh

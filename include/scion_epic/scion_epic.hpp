#pragma once

#include "scion_epic/crypto.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace scion_epic {

constexpr std::uint8_t kPathTypeScion = 1;
constexpr std::uint8_t kPathTypeEpic = 3;
constexpr std::size_t kCommonHeaderSize = 12;
constexpr std::size_t kAddressFixedSize = 16;
constexpr std::size_t kPathMetaSize = 4;
constexpr std::size_t kInfoFieldSize = 8;
constexpr std::size_t kHopFieldSize = 12;
constexpr std::size_t kEpicHeaderSize = 16;
constexpr std::size_t kMaxInfoFields = 3;
constexpr std::size_t kMaxHopFields = 64;

class ByteSpan {
public:
    ByteSpan() = default;
    ByteSpan(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    const std::uint8_t& operator[](std::size_t index) const {
        return data_[index];
    }
    ByteSpan subspan(std::size_t offset, std::size_t count) const;

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

enum class ErrorCode {
    None = 0,
    BufferTooSmall,
    BadVersion,
    UnsupportedPathType,
    BadHeaderLength,
    BadAddressType,
    BadAddressHeader,
    BadPathMeta,
    BadSegmentLengths,
    BadInfoField,
    BadHopField,
    InvalidCurrentInfo,
    InvalidCurrentHop,
    InvalidPathLayout,
    MissingEpicHeader,
    BadEpicHeader,
    MissingForwardingKey,
    HopMacMismatch,
    InterfaceMismatch,
    PathTimestampInFuture,
    HopExpired,
    EpicTimestampInFuture,
    EpicTimestampExpired,
    MissingEpicKey,
    HvfMismatch,
    LhvfMismatch,
    ReplayDetected,
    ReplayFilterFull,
    SerializationOverflow,
    MalformedPacket,
};

enum class HopMacAlgorithm {
    Aes128Cmac,
    Aes128CbcMac,
};

struct Error {
    ErrorCode code = ErrorCode::None;
    std::string message;
    std::size_t offset = 0;
};

template <typename T>
class Result {
public:
    static Result success(T value) {
        Result result;
        result.ok_ = true;
        result.value_ = std::move(value);
        return result;
    }

    static Result failure(ErrorCode code, std::string message,
                          std::size_t offset = 0) {
        Result result;
        result.ok_ = false;
        result.error_ = Error{code, std::move(message), offset};
        return result;
    }

    bool ok() const { return ok_; }
    explicit operator bool() const { return ok_; }

    T& value() { return value_; }
    const T& value() const { return value_; }
    T&& take() { return std::move(value_); }

    const Error& error() const { return error_; }

private:
    bool ok_ = false;
    T value_{};
    Error error_{};
};

struct CommonHeader {
    std::uint8_t version = 0;
    std::uint8_t traffic_class = 0;
    std::uint32_t flow_id = 0;
    std::uint8_t next_header = 0;
    std::uint8_t header_length = 0;
    std::uint16_t payload_length = 0;
    std::uint8_t path_type = kPathTypeScion;
    std::uint8_t dst_type = 0;
    std::uint8_t dst_len_code = 0;
    std::uint8_t src_type = 0;
    std::uint8_t src_len_code = 0;
    std::uint16_t reserved = 0;
};

struct AddressHeader {
    std::uint16_t dst_isd = 0;
    std::uint64_t dst_as = 0;
    std::uint16_t src_isd = 0;
    std::uint64_t src_as = 0;
    std::vector<std::uint8_t> dst_host;
    std::vector<std::uint8_t> src_host;
};

struct PathMeta {
    std::uint8_t curr_inf = 0;
    std::uint8_t curr_hf = 0;
    std::array<std::uint8_t, 3> seg_len{{0, 0, 0}};
};

struct InfoField {
    std::uint8_t flags = 0;
    std::uint8_t reserved = 0;
    std::uint16_t seg_id = 0;
    std::uint32_t timestamp = 0;

    bool peering() const { return (flags & 0x02U) != 0; }
    bool construction_direction() const { return (flags & 0x01U) != 0; }
};

struct HopField {
    std::uint8_t flags = 0;
    std::uint8_t exp_time = 0;
    std::uint16_t cons_ingress = 0;
    std::uint16_t cons_egress = 0;
    Mac6 mac{};

    bool ingress_alert() const { return (flags & 0x02U) != 0; }
    bool egress_alert() const { return (flags & 0x01U) != 0; }
};

struct EpicHeader {
    std::uint32_t epic_ts = 0;
    std::uint32_t counter = 0;
    Mac4 phvf{};
    Mac4 lhvf{};
};

struct Packet {
    CommonHeader common;
    AddressHeader address;
    PathMeta path;
    std::vector<InfoField> info_fields;
    std::vector<HopField> hop_fields;
    std::optional<EpicHeader> epic;
    std::vector<std::uint8_t> payload;

    std::size_t total_hops() const;
    std::size_t total_info_fields() const;
    std::size_t segment_start(std::uint8_t segment) const;
    std::size_t segment_hops(std::uint8_t segment) const;
    std::size_t segment_for_hop(std::size_t hop_index) const;
    const HopField* current_hop() const;
    const InfoField* current_info() const;
    bool is_epic() const;
    std::vector<std::uint8_t> source_origin() const;

    Result<std::vector<std::uint8_t>> serialize() const;
};

struct ParseOptions {
    bool require_exact_header_length = true;
};

Result<Packet> parse_scion_packet(ByteSpan packet,
                                const ParseOptions& options = {});

Block hop_mac_input(const InfoField& info, const HopField& hop,
                    std::uint16_t accumulated_seg_id);

Mac6 calculate_hop_mac(const Key& forwarding_key, const InfoField& info,
                       const HopField& hop, std::uint16_t accumulated_seg_id);

Mac6 calculate_hop_mac_using(HopMacAlgorithm algorithm,
                             const Key& forwarding_key,
                             const InfoField& info, const HopField& hop,
                             std::uint16_t accumulated_seg_id);

std::uint16_t advance_seg_id(std::uint16_t seg_id,
                             const Mac6& hop_mac);

std::vector<std::uint8_t> epic_hvf_input(const Packet& packet,
                                      const EpicHeader& epic);

Mac4 calculate_phvf(const Key& epic_hop_key, const Packet& packet,
                    const EpicHeader& epic);

Mac4 calculate_lhvf(const Key& epic_destination_key, const Packet& packet,
                    const EpicHeader& epic);

struct RouterConfig {
    Key forwarding_key{};
    bool has_forwarding_key = false;
    bool verify_hop_mac = true;
    HopMacAlgorithm hop_mac_algorithm = HopMacAlgorithm::Aes128Cmac;
    bool verify_ingress_interface = true;
    std::uint16_t expected_ingress_interface = 0;
    bool reject_zero_interface = true;

    std::optional<Key> epic_hop_key;
    std::optional<Key> epic_destination_key;
    bool verify_epic = true;
    bool require_epic = false;

    std::uint32_t now_unix = 0;
    bool verify_path_timestamp = true;
    bool verify_hop_expiry = true;
    double path_future_tolerance_seconds = 337.5;

    std::uint32_t epic_max_lifetime_seconds = 2;
    std::uint32_t epic_clock_skew_seconds = 1;
};

struct ValidationReport {
    std::size_t hop_index = 0;
    std::size_t info_index = 0;
    std::uint16_t ingress_interface = 0;
    std::uint16_t egress_interface = 0;
    std::uint16_t seg_id_before = 0;
    std::uint16_t seg_id_after = 0;
    bool phvf_checked = false;
    bool lhvf_checked = false;
};

enum class ReplayStatus {
    Inserted,
    Duplicate,
    Full,
};

struct ReplayKey {
    std::uint16_t src_isd = 0;
    std::uint64_t src_as = 0;
    std::vector<std::uint8_t> src_host;
    std::uint32_t epic_ts = 0;
    std::uint32_t counter = 0;

    bool operator==(const ReplayKey& other) const;
};

struct ReplayKeyHash {
    std::size_t operator()(const ReplayKey& key) const;
};

ReplayKey make_replay_key(const Packet& packet, const EpicHeader& epic);

class ReplayFilter {
public:
    explicit ReplayFilter(std::size_t capacity = 8192,
                          std::uint32_t retention_seconds = 4);

    ReplayStatus check_and_insert(const ReplayKey& key, std::uint32_t now_unix);
    void clear();
    std::size_t size() const;

private:
    struct Entry {
        std::uint32_t expiry = 0;
    };

    void prune(std::uint32_t now_unix);

    std::size_t capacity_;
    std::uint32_t retention_seconds_;
    mutable std::mutex mutex_;
    std::unordered_map<ReplayKey, Entry, ReplayKeyHash> entries_;
};

Result<ValidationReport> validate_at_router(
    const Packet& packet, const RouterConfig& config,
    ReplayFilter* replay_filter = nullptr);

// Applies the egress-side SegID update and advances CurrHF/CurrINF.
// Returns true when another hop remains, false after the final hop.
// The caller must invoke this only after validate_at_router() succeeds.
Result<bool> advance_to_next_hop(Packet& packet);

struct ChainEntry {
    std::size_t hop_index = 0;
    std::uint8_t segment_index = 0;
    std::uint16_t seg_id_before = 0;
    std::uint16_t seg_id_after = 0;
};

struct PathChainReport {
    std::vector<ChainEntry> entries;
};

Result<PathChainReport> verify_path_chain(
    const Packet& packet, const std::vector<Key>& forwarding_keys,
    std::uint32_t now_unix, bool verify_expiry = true,
    HopMacAlgorithm mac_algorithm = HopMacAlgorithm::Aes128Cmac);

}  // namespace scion_epic

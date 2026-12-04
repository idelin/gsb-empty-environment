#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace i3c_audit {

inline constexpr std::uint8_t kBroadcastAddress = 0x7E;
inline constexpr std::uint8_t kHotJoinAddress = 0x02;

inline constexpr std::uint8_t CCC_ENEC = 0x00;
inline constexpr std::uint8_t CCC_DISEC = 0x01;
inline constexpr std::uint8_t CCC_ENTAS0_HOT_JOIN_HEADER = 0x02;
inline constexpr std::uint8_t CCC_RSTDAA = 0x06;
inline constexpr std::uint8_t CCC_ENTDAA = 0x07;
inline constexpr std::uint8_t CCC_DEFTGTS = 0x08;
inline constexpr std::uint8_t CCC_SETDASA = 0x87;
inline constexpr std::uint8_t CCC_SETNEWDA = 0x88;
inline constexpr std::uint8_t CCC_GETACCCR = 0x91;
inline constexpr std::uint8_t CCC_ENEC_DIRECT = 0x80;
inline constexpr std::uint8_t CCC_DISEC_DIRECT = 0x81;

inline constexpr std::uint8_t kEventInterrupt = 0x01;
inline constexpr std::uint8_t kEventCommandRequest = 0x02;
inline constexpr std::uint8_t kEventHotJoin = 0x04;
inline constexpr std::uint8_t kEventMaskAll = 0x07;

inline constexpr std::uint8_t kControllerRoleSecondary = 0b10;

enum class IssueCode : std::uint8_t {
    None = 0,
    MalformedFrame,
    UnknownCcc,
    RoutingError,
    ReservedAddress,
    ParityError,
    InvalidEventMask,
    UnknownDevice,
    AddressInUse,
    PidNotWhitelisted,
    PidAlreadyBound,
    HotJoinDisabled,
    HotJoinAddressConflict,
    IbiUnknownDevice,
    IbiDisabled,
    IbiFlood,
    BcrRoleInvalid,
    SecondaryAclDenied,
    HandoffRequestUnknownDevice,
    ControllerRequestDisabled,
    HandoffAddressMismatch,
    HandoffParityError,
    HandoffTokenUnknown,
    HandoffTokenReplay,
    HandoffTargetUnknown
};

const char* issueCodeName(IssueCode code);

struct Policy {
    bool validate_address_reservation = true;
    bool validate_parity = true;
    bool enforce_pid_allowlist = false;
    bool enforce_secondary_acl = true;
    std::uint32_t ibi_flood_threshold = 8;
    std::uint64_t ibi_window_sequence_span = 128;
};

struct ProvisionalId {
    std::uint64_t raw = 0;
    std::uint16_t manufacturer_id = 0;
    bool random_type = false;
    std::uint16_t part_id = 0;
    std::uint8_t instance_id = 0;
    std::uint16_t additional_id = 0;
};

ProvisionalId decodeProvisionalId(const std::array<std::uint8_t, 6>& bytes);
ProvisionalId decodeProvisionalId(const std::uint8_t* bytes, std::size_t length);
std::array<std::uint8_t, 6> encodeProvisionalId(
    std::uint16_t manufacturer_id,
    bool random_type,
    std::uint16_t part_id,
    std::uint8_t instance_id,
    std::uint16_t additional_id);
std::uint64_t makeProvisionalId(
    std::uint16_t manufacturer_id,
    bool random_type,
    std::uint16_t part_id,
    std::uint8_t instance_id,
    std::uint16_t additional_id);

bool isReservedAddress(std::uint8_t address);
bool isUsableDynamicAddress(std::uint8_t address);
int popcount8(std::uint8_t value);
bool hasOddParity(std::uint8_t value);
std::uint8_t oddParityBit(std::uint8_t data_byte);
std::uint8_t parityEncodedAddress(std::uint8_t address7);
bool decodeParityEncodedAddress(std::uint8_t wire_byte, std::uint8_t& address7);
bool checkWireOddParity(std::uint8_t data_byte, std::uint8_t parity_bit);
std::uint64_t loadBe48(const std::uint8_t* bytes);
std::uint8_t setNewDaWireByte(std::uint8_t new_address7);
std::uint8_t decodeCccAddressByte(std::uint8_t wire_byte);

struct EntdaaRecord {
    ProvisionalId pid;
    std::uint8_t bcr = 0;
    std::uint8_t dcr = 0;
};

std::vector<EntdaaRecord> decodeEntdaaPayload(const std::uint8_t* data, std::size_t length);
std::string cccName(std::uint8_t ccc);
bool isBroadcastCccCode(std::uint8_t ccc);
std::uint8_t controllerRoleFromBcr(std::uint8_t bcr);

struct Issue {
    std::uint64_t sequence = 0;
    IssueCode code = IssueCode::None;
    std::uint8_t address = 0;
    std::uint64_t provisional_id = 0;
    std::string message;
};

struct Verdict {
    bool accepted = false;
    std::vector<Issue> issues;

    bool contains(IssueCode code) const;
    const Issue* find(IssueCode code) const;
};

struct DeviceRecord {
    std::uint8_t address = 0;
    std::uint8_t static_address = 0;
    std::uint64_t provisional_id = 0;
    ProvisionalId pid_info;
    std::uint8_t bcr = 0;
    std::uint8_t dcr = 0;
    std::uint8_t event_mask = 0;
    std::uint64_t accepted_ibi_count = 0;
    std::uint64_t last_ibi_sequence = 0;
    bool active_controller = false;
};

struct CccTransaction {
    std::uint64_t sequence = 0;
    std::uint8_t address = kBroadcastAddress;
    std::uint8_t ccc = CCC_RSTDAA;
    bool read_payload = false;
    std::vector<std::uint8_t> payload;
    std::vector<std::uint8_t> write_parity_bits;
    std::uint64_t handoff_token = 0;
};

struct EntdaaEntry {
    std::array<std::uint8_t, 6> pid_bytes{};
    std::uint8_t bcr = 0;
    std::uint8_t dcr = 0;
    std::uint8_t address = 0;
    std::uint8_t parity_encoded_address_byte = 0;
    bool address_parity_valid = true;
};

struct EntdaaReport {
    std::uint64_t sequence = 0;
    std::vector<EntdaaEntry> entries;
};

struct HotJoinEvent {
    std::uint64_t sequence = 0;
    std::uint8_t header_address = kHotJoinAddress;
    bool header_parity_valid = true;
    std::uint8_t claimed_address = 0;
    std::uint8_t claimed_address_parity_byte = 0;
    bool claimed_address_parity_valid = true;
    std::uint64_t claimed_provisional_id = 0;
};

struct IbiEvent {
    std::uint64_t sequence = 0;
    std::uint8_t source_address = 0;
    bool address_parity_valid = true;
    std::vector<std::uint8_t> mandatory_data_byte;
};

struct HandoffRequestEvent {
    std::uint64_t sequence = 0;
    std::uint8_t address = 0;
    std::uint64_t token_hint = 0;
};

struct HandoffResponseEvent {
    std::uint64_t sequence = 0;
    std::uint8_t target_address = 0;
    std::uint8_t acccr_byte = 0;
    std::uint64_t token = 0;
};

struct HandoffAuthorization {
    Verdict verdict;
    std::uint64_t token = 0;
    std::uint8_t address = 0;
};

class Auditor {
public:
    explicit Auditor(Policy policy = Policy{});

    void addTrustedPid(std::uint64_t provisional_id, std::string label = {});
    void addSecondaryPidAcl(std::uint64_t provisional_id);
    void addSecondaryAddressAcl(std::uint8_t address);
    void addStaticIdentity(
        std::uint8_t dynamic_address,
        std::uint8_t static_address,
        std::uint64_t provisional_id,
        std::uint8_t bcr,
        std::uint8_t dcr);

    void resetBindings(std::uint64_t sequence = 0);

    Verdict observeCcc(const CccTransaction& transaction);
    std::vector<Verdict> processCccStream(const std::vector<CccTransaction>& transactions);
    Verdict observeEntdaa(const EntdaaReport& report);
    Verdict observeHotJoin(const HotJoinEvent& event);
    Verdict observeIbi(const IbiEvent& event);
    HandoffAuthorization requestHandoff(const HandoffRequestEvent& event);
    Verdict observeGetAcccr(const HandoffResponseEvent& event);

    const std::map<std::uint8_t, DeviceRecord>& devices() const;
    const std::vector<Issue>& issues() const;
    bool isTrustedPid(std::uint64_t provisional_id) const;
    bool isSecondaryAclAllowed(const DeviceRecord& device) const;
    const DeviceRecord* findDevice(std::uint8_t address) const;

    std::uint64_t activeControllerAddress() const;
    std::uint64_t handoffCount() const;
    std::uint64_t resetCount() const;
    bool hotJoinEnabled() const;

private:
    struct TokenRecord {
        std::uint8_t address = 0;
        bool used = false;
        std::uint64_t sequence = 0;
    };

    Verdict complete(std::vector<Issue> issues);
    Issue makeIssue(
        std::uint64_t sequence,
        IssueCode code,
        std::uint8_t address,
        std::uint64_t provisional_id,
        std::string message) const;

    DeviceRecord* findDeviceMutable(std::uint8_t address);
    DeviceRecord* findByStaticAddress(std::uint8_t static_address);
    bool addressOccupied(std::uint8_t address, const DeviceRecord* except) const;
    Verdict validateWriteParity(const CccTransaction& transaction, std::vector<Issue>& issues) const;
    Verdict processEventControl(const CccTransaction& transaction, bool enable);
    Verdict processAddressCcc(const CccTransaction& transaction, bool from_static_header);
    Verdict processEntdaaCcc(const CccTransaction& transaction);
    Verdict processDefTgts(const CccTransaction& transaction);
    Verdict processGetAcccr(const HandoffResponseEvent& event);
    std::uint64_t mintToken(std::uint8_t address, std::uint64_t sequence);

    Policy policy_;
    std::set<std::uint64_t> trusted_pids_;
    std::map<std::uint64_t, std::string> trusted_labels_;
    std::set<std::uint64_t> secondary_pid_acl_;
    std::set<std::uint8_t> secondary_address_acl_;
    std::map<std::uint8_t, DeviceRecord> devices_;
    std::map<std::uint64_t, TokenRecord> handoff_tokens_;
    std::map<std::uint8_t, std::deque<std::uint64_t>> ibi_windows_;
    std::vector<Issue> issues_;
    std::uint64_t next_token_ = 1;
    std::uint64_t active_controller_address_ = 0;
    std::uint64_t handoff_count_ = 0;
    std::uint64_t reset_count_ = 0;
    bool hot_join_enabled_ = true;
};

} // namespace i3c_audit

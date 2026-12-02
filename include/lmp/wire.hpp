// LMP (RFC 4204 inspired) wire codec with the hardened 12-byte common
// header and 4-byte aligned objects used by this verification library.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lmp::wire {

constexpr std::size_t kCommonHeaderSize = 12;
constexpr std::size_t kObjectHeaderSize = 4;
constexpr std::size_t kAuthDigestSize = 32;
constexpr std::size_t kAuthKeyIdSize = 4;
constexpr uint8_t kProtocolVersion = 1;

// Common header flags (RFC 4204 §9.1.1 bit ordering: R is the MSB).
constexpr uint8_t kFlagRestart = 0x80U; // LMP_Restart (R)
constexpr uint8_t kFlagCcDown = 0x40U;   // CCDown (C)

// LMP message types (RFC 4204 §9.1). The task's required set is a subset;
// the full standard registry is accepted by the parser.
enum class MsgType : uint16_t {
    Config = 1,
    ConfigAck = 2,
    ConfigNack = 3,
    Hello = 4,
    BeginVerify = 5,
    BeginVerifyAck = 6,
    BeginVerifyNack = 7,
    EndVerify = 8,
    EndVerifyAck = 9,
    Test = 10,
    TestStatusSuccess = 11,
    TestStatusFailure = 12,
    LinkSummary = 13,
    LinkSummaryAck = 14,
    LinkSummaryNack = 15,
};

bool isKnownMsgType(uint16_t type);
const char* msgTypeName(uint16_t type);

// LMP object classes. Values 1..12 follow the IANA LMP Object Class
// registry (CCID=1, NODE_ID=2, LINK_ID=3, INTERFACE_ID=4, MESSAGE_ID=5,
// CONFIG=6, HELLO=7, BEGIN_VERIFY=8, BEGIN_VERIFY_ACK=9, VERIFY_ID=10,
// TE_LINK=11, DATA_LINK=12). Class 250 is the library's custom integrity
// authentication object (private-use range).
enum class ObjectClass : uint8_t {
    CcId = 1,
    NodeId = 2,
    LinkId = 3,
    InterfaceId = 4,
    MessageId = 5,
    Config = 6,
    Hello = 7,
    BeginVerify = 8,
    BeginVerifyAck = 9,
    VerifyId = 10,
    TeLink = 11,
    DataLink = 12,
    IntegrityAuth = 250,
};

// C-Type values used by the objects decoded by this library.
constexpr uint8_t kCcIdLocal = 1;
constexpr uint8_t kCcIdRemote = 2;

constexpr uint8_t kNodeIdIPv4 = 1;
constexpr uint8_t kNodeIdIPv6 = 2;

constexpr uint8_t kMessageIdRequest = 1;
constexpr uint8_t kMessageIdAck = 2;

constexpr uint8_t kConfigCType = 1;

constexpr uint8_t kHelloCType = 1;
constexpr uint8_t kBeginVerifyCType = 1;
constexpr uint8_t kVerifyIdCType = 1;

constexpr uint8_t kTeLinkIPv4 = 1;
constexpr uint8_t kTeLinkIPv6 = 2;
constexpr uint8_t kTeLinkUnnumbered = 3;

constexpr uint8_t kDataLinkCType = 1;

constexpr uint8_t kInterfaceIPv4Local = 1;
constexpr uint8_t kInterfaceIPv4Remote = 2;
constexpr uint8_t kInterfaceUnnumberedLocal = 5;
constexpr uint8_t kInterfaceUnnumberedRemote = 6;

constexpr uint8_t kAuthCType = 1;

// CONFIG object (Class 6, C-Type 1) parameter block used by this library's
// negotiated profile. All fields are big-endian; the block is 12 bytes so the
// object is naturally 4-byte aligned.
struct ConfigParameters {
    uint16_t hello_interval_ms = 1000;
    uint16_t hello_dead_interval_ms = 3000;
    uint16_t verify_interval_ms = 100;
    uint16_t reserved = 0;
    uint32_t reserved2 = 0;
};

enum class ParseError {
    None = 0,
    TruncatedHeader,
    BadVersion,
    UnknownMessageType,
    LengthTooSmall,
    LengthMisaligned,
    LengthOutOfBounds,
    TruncatedObjectHeader,
    BadObjectLength,
    ObjectOverflow,
    BadObjectBody,
    MissingAuthObject,
};

const char* parseErrorString(ParseError error);

inline uint16_t beGet16(const uint8_t* p) {
    return static_cast<uint16_t>(
        (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

inline uint32_t beGet32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void bePut16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    p[1] = static_cast<uint8_t>(value & 0xFFU);
}

inline void bePut32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>((value >> 24) & 0xFFU);
    p[1] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    p[2] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    p[3] = static_cast<uint8_t>(value & 0xFFU);
}

struct CommonHeader {
    uint8_t version_nibble = 0; // high nibble of byte 0 (canonical = 1)
    uint8_t flags = 0;
    uint16_t msg_type = 0;
    uint16_t length = 0; // total message length including the 12-byte header
    uint16_t reserved1 = 0;
    uint32_t reserved2 = 0;
};

// A structural view of one object. `body` points into the caller's packet
// buffer and remains valid only while that buffer is alive.
struct ObjectView {
    uint8_t cls = 0;
    uint8_t ctype = 0;
    bool negotiable = false; // N bit
    uint16_t length = 0;     // total object length including 4-byte header
    std::size_t header_offset = 0;
    std::size_t body_offset = 0;
    std::size_t body_length = 0; // length - 4 (includes zero padding)
    const uint8_t* body = nullptr;
};

struct CcIdInfo {
    uint32_t local = 0;  // C-Type 1: sender's own CC_ID
    uint32_t remote = 0; // C-Type 2: echoed peer CC_ID
    bool has_local = false;
    bool has_remote = false;
};

struct NodeIdInfo {
    bool ipv6 = false;
    uint32_t ipv4 = 0;
    std::array<uint8_t, 16> ipv6_bytes{};
    bool present = false;
};

struct MessageIdInfo {
    uint32_t id = 0;
    bool is_ack = false;
    bool present = false;
};

struct HelloInfo {
    uint32_t tx_seq = 0;
    uint32_t rcv_seq = 0;
    bool present = false;
};

struct BeginVerifyInfo {
    uint16_t verify_interval_ms = 0;
    uint16_t number_of_data_links = 0;
    bool present = false;
};

struct VerifyIdInfo {
    uint32_t id = 0;
    bool present = false;
};

struct TeLinkInfo {
    uint8_t ctype = 0;
    uint32_t local_id = 0;
    uint32_t remote_id = 0;
    std::array<uint8_t, 16> ipv6_local{};
    std::array<uint8_t, 16> ipv6_remote{};
    bool present = false;

    // The identifier used for TE-link registry lookup (local id preferred).
    uint32_t linkId() const { return local_id != 0 ? local_id : remote_id; }
};

struct DataLinkInfo {
    uint32_t local_interface = 0;
    uint32_t remote_interface = 0;
};

struct AuthInfo {
    uint32_t key_id = 0;
    std::array<uint8_t, kAuthDigestSize> digest{};
    std::size_t digest_offset = 0; // absolute offset of the 32-byte digest
    bool present = false;
};

struct ParsedMessage {
    CommonHeader header{};
    std::vector<ObjectView> objects;
    CcIdInfo cc_id;
    NodeIdInfo node_id;
    MessageIdInfo message_id;     // C-Type 1 request MESSAGE_ID
    MessageIdInfo message_id_ack; // C-Type 2 MESSAGE_ID_ACK
    HelloInfo hello;
    BeginVerifyInfo begin_verify;
    VerifyIdInfo verify_id;
    TeLinkInfo te_link;
    std::vector<DataLinkInfo> data_links;
    std::vector<uint32_t> interface_ids; // decoded INTERFACE_ID objects
    ConfigParameters config{};
    bool config_present = false;
    AuthInfo auth;
};

// Strictly parse one LMP datagram. On success `out` is fully populated and
// all ObjectView pointers alias `data`. Returns the first structural error.
ParseError parseMessage(const uint8_t* data, std::size_t len, ParsedMessage& out);
ParseError parseMessage(const std::vector<uint8_t>& packet, ParsedMessage& out);

// Convenience: encode a CONFIG parameter block into an object body.
std::vector<uint8_t> encodeConfigBody(const ConfigParameters& params);
bool decodeConfigBody(const uint8_t* body, std::size_t body_len,
                      ConfigParameters& out);

// Fluent message encoder. Produces a complete, 4-byte aligned datagram with
// the 12-byte common header. The integrity object is added with an all-zero
// digest placeholder; sign it afterwards with AuthKeyStore::sign.
class MessageBuilder {
public:
    MessageBuilder(uint16_t msg_type, uint8_t flags = 0);
    MessageBuilder(MsgType msg_type, uint8_t flags = 0);

    MessageBuilder& addObject(uint8_t cls, uint8_t ctype,
                            const uint8_t* body, std::size_t body_len,
                            bool negotiable = false);
    MessageBuilder& addObject(uint8_t cls, uint8_t ctype,
                                const std::vector<uint8_t>& body,
                                bool negotiable = false);

    MessageBuilder& addCcId(uint32_t local_cc_id, uint32_t remote_cc_id);
    MessageBuilder& addNodeId(uint32_t ipv4_node_id);
    MessageBuilder& addNodeIdIpv6(const std::array<uint8_t, 16>& ipv6);
    MessageBuilder& addMessageId(uint32_t id);
    MessageBuilder& addMessageIdAck(uint32_t id);
    MessageBuilder& addHello(uint32_t tx_seq, uint32_t rcv_seq);
    MessageBuilder& addBeginVerify(uint16_t interval_ms, uint16_t num_data_links);
    MessageBuilder& addVerifyId(uint32_t verify_id);
    MessageBuilder& addTeLink(uint32_t local_link_id, uint32_t remote_link_id,
                               uint8_t ctype = kTeLinkUnnumbered);
    MessageBuilder& addDataLink(uint32_t local_interface,
                                uint32_t remote_interface = 0);
    MessageBuilder& addInterfaceId(uint32_t interface_id, uint8_t ctype);
    MessageBuilder& addConfig(const ConfigParameters& params);

    // Append the Class 250 authentication object with a zero digest.
    MessageBuilder& addAuthPlaceholder(uint32_t key_id);

    std::vector<uint8_t> build() const;

    const std::vector<uint8_t>& buffer() const { return buffer_; }
    std::vector<uint8_t>& mutableBuffer() { return buffer_; }

private:
    void appendObjectHeader(uint8_t cls, uint8_t ctype, uint16_t object_len,
                            bool negotiable);

    std::vector<uint8_t> buffer_;
};

} // namespace lmp::wire

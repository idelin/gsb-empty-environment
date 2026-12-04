// SPDX-License-Identifier: MIT
//
// zigbee_audit.hpp - Zero-dependency C++17 Zigbee 3.0 (Zigbee PRO R22)
// NWK/APS frame audit library:
//   * little-endian NWK / APS header and Auxiliary Header parsing
//   * spec AES-CCM* (Security Level 0..7, MIC-32/64/128) driven by a
//     host-injected AES-128 block-encryption callback
//   * stateful per-IEEE frame-counter replay/saturation arbitration and
//     key-sequence / Trust Center link-key policy enforcement
//
// The library never implements AES itself: the host supplies an AES-128
// block encryption function (see AesProvider). A header-only reference
// AES is available in zigbee_audit/soft_aes128.hpp for tests and hosts
// that do not already ship a hardened implementation.

#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <utility>
#include <string>
#include <vector>

namespace zigbee_audit {

constexpr std::size_t kAesKeyLen = 16;
constexpr std::size_t kIeeeLen = 8;
constexpr std::size_t kFrameCounterLen = 4;
constexpr std::size_t kCcmNonceLen = 13; // 8 IEEE + 4 frame counter + 1 sec ctrl
constexpr std::uint32_t kFrameCounterMax = 0xFFFFFFFFu;

// The well-known global/default Trust Center link key defined by ZigBee:
// ASCII "ZigBeeAlliance09". It is a public, network-wide bootstrap key and
// must be blocked for a peer once a unique link key has been negotiated.
inline constexpr std::array<std::uint8_t, kAesKeyLen> kDefaultTcLinkKey = {
    0x5A, 0x69, 0x67, 0x42, 0x65, 0x65, 0x41, 0x6C,
    0x6C, 0x69, 0x61, 0x6E, 0x63, 0x65, 0x30, 0x39};

using Key128 = std::array<std::uint8_t, kAesKeyLen>;

// 64-bit IEEE address stored in *on-wire transmission order* (the same 8
// bytes that appear in the Auxiliary Header and in the CCM* nonce).
using Ieee64 = std::array<std::uint8_t, kIeeeLen>;

// Host-injected AES-128 single-block encryption primitive.
//   key        : 16-byte AES-128 key
//   block_in   : 16-byte plaintext block
//   block_out  : 16-byte ciphertext block (may alias block_in)
//   context    : opaque host context supplied through AesProvider::context
using Aes128BlockFn = void (*)(const std::uint8_t* key,
                               const std::uint8_t* block_in,
                               std::uint8_t* block_out,
                               void* context);

struct AesProvider {
  Aes128BlockFn encrypt_block = nullptr;
  void* context = nullptr;

  bool valid() const noexcept { return encrypt_block != nullptr; }
};

// Zigbee Security Control "Security Level" sub-field (3 bits).
enum class SecurityLevel : std::uint8_t {
  None = 0,        // no security (M=0, no encryption)
  Mic32 = 1,       // integrity only, 4-byte MIC
  Mic64 = 2,       // integrity only, 8-byte MIC
  Mic128 = 3,      // integrity only, 16-byte MIC
  EncMic32 = 4,    // encryption + 4-byte MIC
  EncMic64 = 5,    // encryption + 8-byte MIC (Zigbee PRO default policy)
  EncMic128 = 6,   // encryption + 16-byte MIC
  Reserved7 = 7    // reserved by Zigbee PRO R22; decoded but rejected by CCM*
};

// Zigbee Security Control "Key Identifier" sub-field (2 bits).
enum class KeyIdentifier : std::uint8_t {
  Reserved0 = 0,
  NetworkKey = 1,        // NWK network key; Aux header carries Key Sequence Number
  KeyTransportKey = 2,
  TrustCenterLinkKey = 3 // TC / application link key
};

enum class Layer : std::uint8_t { Nwk = 0, Aps = 1 };

// How the parser decides whether the 1-byte Key Sequence Number is present.
enum class KsnRule : std::uint8_t {
  Auto,   // Spec convention: present for Key Identifier = NetworkKey (0x01)
  Always, // Treat the trailing byte of every Auxiliary Header as KSN
  Never   // Auxiliary Header never contains KSN
};

// Stable machine-readable audit status. A non-Ok status means the frame
// must not be accepted; the engine never advances replay state on failure.
enum class Status : int {
  Ok = 0,
  InvalidArgument,
  AesProviderMissing,
  BufferTooSmall,
  TruncatedFrame,
  MalformedFrameControl,
  AuxHeaderTruncated,
  SecurityHeaderMissing,
  SecurityNotEnabled,
  UnsupportedSecurityLevel,
  UnsupportedKeyIdentifier,
  SecurityLevelDowngrade,
  MicVerificationFailed,
  ReplayFrameCounter,
  CounterSaturatedLocked,
  UnknownSender,
  SenderIdentityMismatch,
  ApsSourceAddressMismatch,
  UnknownKeySequence,
  StaleKeySequence,
  DefaultTcKeyBlocked,
  LinkKeyNotProvisioned,
  ApsParseError,
  InternalError
};

const char* status_name(Status status) noexcept;
const char* status_description(Status status) noexcept;

// MIC tag length in bytes for a raw Security Level value:
//   0 -> 0 (no MIC), 1 -> 4, 2 -> 8, 3 -> 16,
//   4 -> 4, 5 -> 8, 6 -> 16, 7 -> -1 (reserved/unsupported).
int mic_length_for_level(std::uint8_t security_level) noexcept;

// True for levels 4..6 which encrypt the protected payload with CCM* CTR.
bool level_encrypts_payload(std::uint8_t security_level) noexcept;

// Little-endian decoders/encoders (Zigbee multi-byte fields are LE).
std::uint16_t le_read_u16(const std::uint8_t* p) noexcept;
std::uint32_t le_read_u32(const std::uint8_t* p) noexcept;
void le_write_u16(std::uint8_t* p, std::uint16_t value) noexcept;
void le_write_u32(std::uint8_t* p, std::uint32_t value) noexcept;

// Build an on-wire-order IEEE address from a canonical EUI-64 integer
// (e.g. 0x00124B001CC0F29D -> {0x9D,0xF2,0xC0,0x1C,0x00,0x4B,0x12,0x00}).
Ieee64 ieee_from_u64(std::uint64_t canonical_eui64) noexcept;
std::uint64_t ieee_to_u64(const Ieee64& address) noexcept;
std::string ieee_to_string(const Ieee64& address); // canonical "XX:XX:...:XX"

// Constant-time byte comparison (MIC verification helper).
bool constant_time_equal(const std::uint8_t* a, const std::uint8_t* b,
                        std::size_t length) noexcept;

// Decoded Auxiliary Header. All fields are copied out of the frame; the
// structure never owns or references frame memory beyond integer values.
struct AuxHeader {
  std::uint8_t security_control = 0;
  std::uint8_t security_level = 0; // low 3 bits
  std::uint8_t key_identifier = 0; // bits 3..4
  bool extended_nonce = false;     // bit 5: 64-bit source address present
  std::uint32_t frame_counter = 0;
  bool has_ieee = false;
  Ieee64 ieee{};
  bool has_key_sequence = false;
  std::uint8_t key_sequence = 0;
  std::size_t start_offset = 0; // offset of Security Control byte
  std::size_t end_offset = 0;   // offset immediately after the header
};

// Decoded NWK frame header (fixed fields plus multicast/source-route
// options and the optional Auxiliary Header).
struct NwkHeaderView {
  std::uint16_t frame_control = 0;
  std::uint8_t frame_type = 0;        // bits 0..1 (0=data, 1=command)
  std::uint8_t protocol_version = 0;  // bits 2..5 (Zigbee PRO = 2)
  bool multicast = false;              // FC bit 8
  bool security_enabled = false;      // FC bit 9
  bool source_route = false;          // FC bit 10
  bool extended_source_fc = false;    // FC bit 11
  std::uint16_t destination_address = 0;
  std::uint16_t source_address = 0;   // 16-bit NWK address
  std::uint8_t radius = 0;
  std::uint8_t sequence_number = 0;
  std::size_t fixed_header_end = 0;   // after fixed + optional NWK fields
  bool has_aux = false;
  AuxHeader aux{};
  std::size_t payload_offset = 0;     // start of NWK payload (embedded APS)
  std::size_t frame_length = 0;
};

// Decoded APS frame header (unicast data layout) plus optional APS Aux.
struct ApsHeaderView {
  std::uint8_t frame_control = 0;
  std::uint8_t frame_type = 0;     // bits 0..1 (0=data, 1=command, 2=ack)
  std::uint8_t delivery_mode = 0;  // bits 2..3 (0=unicast,1=indirect,2=bcast,3=group)
  bool ack_request = false;
  bool security_enabled = false;   // FC bit 5
  bool extended_header = false;    // FC bit 6
  std::uint8_t destination_endpoint = 0;
  std::uint16_t group_address = 0;
  std::uint16_t cluster_identifier = 0;
  std::uint16_t profile_identifier = 0;
  std::uint8_t source_endpoint = 0;
  std::uint8_t aps_counter = 0;
  std::size_t fixed_header_end = 0;
  bool has_aux = false;
  AuxHeader aux{};
  std::size_t payload_offset = 0; // start of APS ASDU (protected payload)
};

// Bounds-checked parsers. Return Status::Ok on success; on failure the
// output structure is left in a partially initialized state.
Status parse_aux_header(const std::uint8_t* frame, std::size_t length,
                        std::size_t offset, AuxHeader& out,
                        KsnRule ksn_rule = KsnRule::Auto) noexcept;

Status parse_nwk_header(const std::uint8_t* frame, std::size_t length,
                        NwkHeaderView& out,
                        KsnRule ksn_rule = KsnRule::Auto) noexcept;

Status parse_aps_header(const std::uint8_t* frame, std::size_t length,
                        ApsHeaderView& out,
                        KsnRule ksn_rule = KsnRule::Auto) noexcept;

// ---------------------------------------------------------------------------
// AES-CCM* (RFC 3610 CCM with L=2, 13-byte Zigbee nonce; CCM* M=0 allowed)
// ---------------------------------------------------------------------------

struct CcmParams {
  const AesProvider* aes = nullptr;
  const std::uint8_t* key = nullptr;          // 16 bytes
  // Wire Security Control byte: its low 3 bits select MIC length and whether
  // the payload is encrypted (the actual on-wire protection policy).
  std::uint8_t security_control = 0;
  // Byte placed at nonce[12]. The audit engine overwrites the Security
  // Level bits with the enforced policy level here (NWK normalization).
  // For ordinary frames this equals security_control.
  std::uint8_t nonce_security_control = 0;
  const std::uint8_t* ieee = nullptr;         // 8-byte sender IEEE (wire order)
  std::uint32_t frame_counter = 0;
  const std::uint8_t* aad = nullptr;         // authenticated header bytes
  std::size_t aad_length = 0;
  // seal: plaintext; open: ciphertext-or-plaintext followed by the MIC.
  const std::uint8_t* input = nullptr;
  std::size_t input_length = 0;
  // seal: receives input_length + MIC length bytes;
  // open: receives input_length - MIC length plaintext bytes.
  std::uint8_t* output = nullptr;
  std::size_t output_capacity = 0;
};

// Build the canonical 13-byte CCM* nonce: IEEE(8) || FC LE(4) || secCtrl(1).
void ccm_build_nonce13(const std::uint8_t ieee[8], std::uint32_t frame_counter,
                       std::uint8_t security_control,
                       std::uint8_t nonce[13]) noexcept;

// Seal (authenticate and optionally encrypt). On success *output_length is
// the number of bytes written (protected payload + MIC).
Status ccm_star_seal(const CcmParams& params, std::size_t* output_length) noexcept;

// Open (verify MIC in constant time and optionally decrypt). Returns
// Status::MicVerificationFailed on tag mismatch. On success *output_length
// is the recovered plaintext length.
Status ccm_star_open(const CcmParams& params, std::size_t* output_length) noexcept;

// Replace the low 3 Security Level bits of a wire Security Control byte
// with the enforced policy level, preserving Key Identifier / Extended Nonce
// / reserved bits.
std::uint8_t apply_effective_level(std::uint8_t wire_security_control,
                                   std::uint8_t effective_level) noexcept;

// ---------------------------------------------------------------------------
// Stateful audit engine
// ---------------------------------------------------------------------------

struct AuditPolicy {
  // Minimum accepted raw Security Level (numeric enum order). Wire levels
  // below this are rejected as SecurityLevelDowngrade before crypto.
  std::uint8_t min_nwk_level = static_cast<std::uint8_t>(SecurityLevel::EncMic64);
  std::uint8_t min_aps_level = static_cast<std::uint8_t>(SecurityLevel::EncMic64);
  // Effective level stamped into the NWK verification nonce per the
  // anti-tamper normalization rule. Defaults to the floor.
  std::uint8_t effective_nwk_level = static_cast<std::uint8_t>(SecurityLevel::EncMic64);
  std::uint8_t effective_aps_level = static_cast<std::uint8_t>(SecurityLevel::EncMic64);
  KsnRule ksn_rule = KsnRule::Auto;
  // Reject NWK Key Sequence Numbers other than the active network key seq.
  bool enforce_active_nwk_key_sequence = true;
  // Lock a device/layer counter permanently once a valid 0xFFFFFFFF counter
  // is observed (no wrap to 0x00000000).
  bool lock_counter_on_saturation = true;
  // After a per-peer unique TC link key is negotiated, frames authenticated
  // with the global default ZigBeeAlliance09 key are classified blocked.
  bool block_default_tc_key_after_negotiation = true;
  // Allow frames from IEEE/16-bit senders not present in the device registry
  // (counter state is still keyed by the claimed IEEE).
  bool allow_unknown_senders = true;
  // Require the NWK frame to carry the Security bit.
  bool require_nwk_security = true;
};

struct AuditReport {
  Status status = Status::Ok;
  Layer failed_layer = Layer::Nwk;
  std::string detail;

  bool nwk_secured = false;
  bool aps_secured = false;
  Ieee64 sender_ieee{};
  std::uint32_t nwk_frame_counter = 0;
  std::uint32_t aps_frame_counter = 0;
  std::uint8_t nwk_key_sequence = 0;
  bool nwk_key_sequence_present = false;
  std::uint8_t aps_key_identifier = 0;

  NwkHeaderView nwk_header{};
  ApsHeaderView aps_header{};

  // Recovered NWK payload (the inner APS frame) on NWK success.
  std::vector<std::uint8_t> nwk_plaintext;
  // Recovered APS ASDU (application payload) on full dual-layer success.
  std::vector<std::uint8_t> aps_plaintext;

  bool nwk_counter_committed = false;
  bool aps_counter_committed = false;
  bool saturation_locked = false;

  bool ok() const noexcept { return status == Status::Ok; }
};

class AuditEngine {
 public:
  AuditEngine(AesProvider aes, AuditPolicy policy = AuditPolicy{});

  void set_aes_provider(AesProvider aes) noexcept;
  const AuditPolicy& policy() const noexcept;

  // Bind a 16-bit NWK address to its 64-bit IEEE address (identity anchor
  // for Extended Nonce / source-address spoofing checks).
  void register_device(const Ieee64& ieee, std::uint16_t nwk_address);
  bool has_device(const Ieee64& ieee) const;
  bool has_nwk_address(std::uint16_t nwk_address) const;

  // Network key ring indexed by Key Sequence Number, plus the active seq.
  void add_network_key(std::uint8_t key_sequence, const Key128& key);
  void set_active_network_key_sequence(std::uint8_t key_sequence);
  std::uint8_t active_network_key_sequence() const noexcept;
  bool has_network_key(std::uint8_t key_sequence) const;

  // Trust Center link key state. The engine starts with the global default
  // ZigBeeAlliance09 bootstrap key. Negotiating a unique per-peer link key
  // installs it and (under policy) blocks the default key for that peer.
  void set_default_tc_link_key(const Key128& key);
  const Key128& default_tc_link_key() const noexcept;
  void complete_link_key_negotiation(const Ieee64& peer_ieee,
                                    const Key128& unique_link_key,
                                    std::uint16_t nwk_address = 0xFFFF);
  bool link_key_negotiated(const Ieee64& peer_ieee) const;
  void set_default_tc_key_blocked_globally(bool blocked) noexcept;
  bool default_tc_key_blocked_globally() const noexcept;

  // Audit one raw NWK frame (which may embed a secured APS frame).
  AuditReport audit(const std::uint8_t* frame, std::size_t length);
  AuditReport audit(const std::vector<std::uint8_t>& frame);

  // State inspection (primarily for tests / gateway telemetry).
  bool nwk_has_counter(const Ieee64& ieee) const;
  std::uint32_t nwk_high_water(const Ieee64& ieee) const;
  bool nwk_locked(const Ieee64& ieee) const;
  bool aps_has_counter(const Ieee64& ieee) const;
  std::uint32_t aps_high_water(const Ieee64& ieee) const;
  bool aps_locked(const Ieee64& ieee) const;
  std::size_t device_count() const;
  void reset_counter_state();

 private:
  struct LayerCounterState {
    bool seen = false;
    std::uint32_t high_water = 0;
    bool saturated_locked = false;
    std::uint64_t accepted_frames = 0;
  };

  struct DeviceState {
    Ieee64 ieee{};
    std::uint16_t nwk_address = 0xFFFF;
    bool nwk_address_bound = false;
    LayerCounterState nwk{};
    LayerCounterState aps{};
    Key128 unique_tc_link_key{};
    bool unique_link_key_negotiated = false;
  };

  struct KeyRingEntry {
    Key128 key{};
  };

  AesProvider aes_;
  AuditPolicy policy_;
  std::vector<DeviceState> devices_; // small N; linear lookup keeps it embeddable
  std::vector<std::pair<std::uint8_t, Key128>> network_keys_;
  std::uint8_t active_nwk_key_seq_ = 0;
  Key128 default_tc_link_key_ = kDefaultTcLinkKey;
  bool default_tc_blocked_global_ = false;

  DeviceState* find_device(const Ieee64& ieee);
  const DeviceState* find_device(const Ieee64& ieee) const;
  DeviceState& get_or_create_device(const Ieee64& ieee);
  DeviceState* find_device_by_nwk(std::uint16_t nwk_address);
  const DeviceState* find_device_by_nwk(std::uint16_t nwk_address) const;
  const Key128* find_network_key(std::uint8_t key_sequence) const;

  Status verify_nwk_layer(const std::uint8_t* frame, std::size_t length,
                          const NwkHeaderView& nwk, AuditReport& report,
                          DeviceState*& device);
  Status verify_aps_layer(const std::uint8_t* aps_frame, std::size_t aps_len,
                           const Ieee64& nwk_sender, AuditReport& report,
                           DeviceState& device);
};

} // namespace zigbee_audit

#ifndef PMF_ENGINE_HPP
#define PMF_ENGINE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pmf {

using byte = std::uint8_t;
using bytes = std::vector<byte>;
using mac_address = std::array<byte, 6>;
using aes_key = std::array<byte, 16>;
using ccm_nonce = std::array<byte, 13>;
using truncated_mic = std::array<byte, 8>;

inline constexpr std::size_t kMacHeaderSize = 24;
inline constexpr std::size_t kCcmpHeaderSize = 8;
inline constexpr std::size_t kCcmpMicSize = 8;
inline constexpr std::size_t kMmieSize = 18;
inline constexpr std::size_t kMmieMicOffset = 10;
inline constexpr std::uint8_t kMmieElementId = 76;
inline constexpr std::uint8_t kMmieLength = 16;
inline constexpr std::uint16_t kIgTkKeyIdPrimary = 4;
inline constexpr std::uint16_t kIgTkKeyIdSecondary = 5;
inline constexpr std::uint64_t kMax48BitSequence = (std::uint64_t{1} << 48) - 1;
inline constexpr std::uint8_t kManagementSubtypeAssociationRequest = 0;
inline constexpr std::uint8_t kManagementSubtypeDisassociation = 10;
inline constexpr std::uint8_t kManagementSubtypeDeauthentication = 12;
inline constexpr std::uint8_t kManagementSubtypeAction = 13;
inline constexpr std::uint8_t kSaQueryCategory = 8;
inline constexpr std::uint8_t kSaQueryRequestAction = 0;
inline constexpr std::uint8_t kSaQueryResponseAction = 1;

enum class error_code : int {
    ok = 0,
    malformed_frame,
    invalid_mac_header,
    protected_bit_required,
    bad_ccmp_header,
    ext_iv_missing,
    ccm_authentication_failed,
    bip_authentication_failed,
    replay_sequence,
    sequence_exhausted,
    bad_mmie,
    bad_mmie_length,
    mmie_not_at_tail,
    duplicate_mmie,
    invalid_igtk_key_id,
    igtk_slot_missing,
    igtk_slot_retired,
    sa_query_transaction_mismatch,
    invalid_argument,
    random_unavailable
};

const char* error_text(error_code error);

inline std::uint16_t read_le16(const byte* value) {
    return static_cast<std::uint16_t>(value[0]) |
           static_cast<std::uint16_t>(value[1]) << 8;
}

inline void write_le16(byte* value, std::uint16_t number) {
    value[0] = static_cast<byte>(number & 0xffu);
    value[1] = static_cast<byte>((number >> 8) & 0xffu);
}

inline std::uint64_t read_le48(const byte* value) {
    std::uint64_t number = 0;
    for (std::size_t i = 0; i < 6; ++i) {
        number |= static_cast<std::uint64_t>(value[i]) << (8 * i);
    }
    return number;
}

inline void write_le48(byte* value, std::uint64_t number) {
    for (std::size_t i = 0; i < 6; ++i) {
        value[i] = static_cast<byte>((number >> (8 * i)) & 0xffu);
    }
}

struct mac_header {
    std::uint16_t frame_control = 0;
    std::uint16_t duration = 0;
    mac_address address1{};
    mac_address address2{};
    mac_address address3{};
    std::uint16_t sequence_control = 0;
};

std::uint8_t frame_type(const mac_header& header);
std::uint8_t frame_subtype(const mac_header& header);
bool frame_is_protected(const mac_header& header);
bool parse_mac_header(const bytes& frame, mac_header& header, error_code& error);

class Aes128 {
public:
    explicit Aes128(const aes_key& key);
    void encrypt_block(const byte input[16], byte output[16]) const;

private:
    std::array<byte, 176> round_keys_{};
};

bytes aes_cmac_128(const aes_key& key, const byte* data, std::size_t length);
bytes aes_cmac_128(const aes_key& key, const bytes& data);
bool constant_time_equal(const byte* left, const byte* right, std::size_t length);

bool ccm_seal_128(const aes_key& key,
                  const ccm_nonce& nonce,
                  const bytes& aad,
                  const bytes& plaintext,
                  bytes& ciphertext,
                  bytes& encrypted_tag);

bool ccm_open_128(const aes_key& key,
                  const ccm_nonce& nonce,
                  const bytes& aad,
                  const bytes& ciphertext,
                  const bytes& encrypted_tag,
                  bytes& plaintext);

struct ccmp_header_info {
    std::uint64_t packet_number = 0;
    byte key_identifier_byte = 0;
    std::uint8_t key_index = 0;
    bool extended_iv = false;
};

bool parse_ccmp_header(const byte header[kCcmpHeaderSize],
                       ccmp_header_info& info,
                       error_code& error);
std::array<byte, kCcmpHeaderSize> make_ccmp_header(std::uint64_t packet_number,
                                                    std::uint8_t key_index = 0);
std::array<byte, kMacHeaderSize> build_unicast_aad(const std::array<byte, kMacHeaderSize>& header);
ccm_nonce build_management_nonce(const mac_address& transmitter, std::uint64_t packet_number);

bool protect_unicast_management(const aes_key& key,
                                const bytes& mac_header24,
                                const bytes& management_body,
                                std::uint64_t packet_number,
                                bytes& protected_frame,
                                error_code& error,
                                std::uint8_t ccmp_key_index = 0);

bool open_unicast_management(const aes_key& key,
                             const bytes& protected_frame,
                             bytes& management_body,
                             ccmp_header_info& ccmp_info,
                             error_code& error);

struct mmie_info {
    std::size_t offset = 0;
    std::uint16_t key_id = 0;
    std::uint64_t ipn = 0;
    truncated_mic mic{};
};

bool parse_mmie_frame(const bytes& frame, mmie_info& info, error_code& error);
std::array<byte, kMmieSize> make_mmie(std::uint16_t key_id,
                                      std::uint64_t ipn,
                                      const truncated_mic& mic);
bytes build_bip_input(const bytes& frame, std::size_t mmie_offset);
bool compute_bip_mic(const aes_key& key,
                     const bytes& frame,
                     std::size_t mmie_offset,
                     truncated_mic& mic);

bool protect_broadcast_management(const aes_key& key,
                                 std::uint16_t key_id,
                                 std::uint64_t ipn,
                                 const bytes& mac_header24,
                                 const bytes& management_body,
                                 bytes& protected_frame,
                                 error_code& error);

enum class association_state {
    inactive,
    pmf_active,
    sa_query_pending,
    release_pending,
    released
};

enum class disposition {
    ignored,
    protected_frame_accepted,
    authenticated_teardown,
    sa_query_started,
    sa_query_already_pending,
    sa_query_response_matched,
    sa_query_response_mismatch,
    timeout_release_required
};

struct frame_result {
    error_code status = error_code::ok;
    disposition action = disposition::ignored;
    association_state state = association_state::inactive;
    bytes outbound;
    bytes body;
    std::uint16_t transaction_id = 0;
    std::uint64_t sequence = 0;
    std::string message;
};

struct sa_query_config {
    std::uint64_t timeout_ms = 1000;
};

using random_u16_source = std::function<std::uint16_t()>;

std::uint16_t system_random_u16();

class pmf_session {
public:
    pmf_session(mac_address peer_address,
                mac_address local_bssid,
                aes_key pairwise_key,
                random_u16_source random_source = {},
                sa_query_config config = {});

    association_state state() const noexcept;
    std::uint64_t last_accepted_pn() const noexcept;
    std::uint64_t transmit_pn() const noexcept;
    std::uint16_t pending_transaction_id() const noexcept;
    bool has_pending_sa_query() const noexcept;

    void set_transmit_pn(std::uint64_t packet_number);
    void confirm_release();

    frame_result handle_frame(const bytes& frame, std::uint64_t now_ms);
    frame_result poll(std::uint64_t now_ms);

    static bytes sa_query_request_body(std::uint16_t transaction_id);
    static bytes sa_query_response_body(std::uint16_t transaction_id);

private:
    frame_result start_sa_query(const bytes& suspicious_frame, std::uint64_t now_ms);
    frame_result handle_protected_frame(const bytes& frame, std::uint64_t now_ms);
    frame_result make_result(error_code status,
                             disposition action,
                             const std::string& message = {});

    mac_address peer_address_;
    mac_address local_bssid_;
    aes_key pairwise_key_;
    random_u16_source random_source_;
    sa_query_config config_;

    association_state state_ = association_state::pmf_active;
    std::uint64_t last_accepted_pn_ = 0;
    bool has_accepted_pn_ = false;
    std::uint64_t transmit_pn_ = 1;

    bool sa_query_pending_ = false;
    std::uint16_t transaction_id_ = 0;
    std::uint64_t query_deadline_ms_ = 0;
};

class igtk_store {
public:
    error_code install(std::uint16_t key_id, const aes_key& key);
    error_code retire(std::uint16_t key_id);
    error_code rotate(std::uint16_t new_key_id, const aes_key& new_key);

    bool installed(std::uint16_t key_id) const;
    bool retired(std::uint16_t key_id) const;
    std::uint64_t last_accepted_ipn(std::uint16_t key_id) const;

    error_code protect_next(std::uint16_t key_id,
                            const bytes& mac_header24,
                            const bytes& management_body,
                            bytes& output_frame);

    error_code verify(const bytes& frame,
                     std::uint64_t& accepted_ipn,
                     bytes* management_body = nullptr);

private:
    struct slot {
        aes_key key{};
        bool installed = false;
        bool retired = false;
        bool has_accepted_ipn = false;
        std::uint64_t last_accepted_ipn = 0;
        std::uint64_t next_transmit_ipn = 1;
    };

    slot& slot_for(std::uint16_t key_id);
    const slot& slot_for(std::uint16_t key_id) const;
    static bool valid_key_id(std::uint16_t key_id);

    std::array<slot, 6> slots_{};
};

} // namespace pmf

#endif

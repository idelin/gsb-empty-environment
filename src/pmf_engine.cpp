#include "pmf/pmf_engine.hpp"

#include <algorithm>
#include <chrono>
#include <random>
#include <utility>

namespace pmf {

const char* error_text(error_code error) {
    switch (error) {
    case error_code::ok: return "ok";
    case error_code::malformed_frame: return "frame is too short or malformed";
    case error_code::invalid_mac_header: return "invalid 802.11 MAC header";
    case error_code::protected_bit_required: return "Protected Frame bit is not set";
    case error_code::bad_ccmp_header: return "invalid CCMP header";
    case error_code::ext_iv_missing: return "CCMP ExtIV bit is not set";
    case error_code::ccm_authentication_failed: return "AES-CCM authentication failed";
    case error_code::bip_authentication_failed: return "AES-CMAC BIP authentication failed";
    case error_code::replay_sequence: return "sequence number is not strictly greater than the last accepted";
    case error_code::sequence_exhausted: return "48-bit sequence number space is exhausted";
    case error_code::bad_mmie: return "missing or invalid Management MIC Information Element";
    case error_code::bad_mmie_length: return "MMIE length is not 16";
    case error_code::mmie_not_at_tail: return "MMIE is not the final frame element";
    case error_code::duplicate_mmie: return "multiple MMIE elements are present";
    case error_code::invalid_igtk_key_id: return "IGTK KeyID must be 4 or 5";
    case error_code::igtk_slot_missing: return "IGTK slot is not installed";
    case error_code::igtk_slot_retired: return "IGTK slot has been retired";
    case error_code::sa_query_transaction_mismatch: return "SA Query transaction ID does not match";
    case error_code::invalid_argument: return "invalid argument";
    case error_code::random_unavailable: return "random source is unavailable";
    }
    return "unknown error";
}

std::uint8_t frame_type(const mac_header& header) {
    return static_cast<std::uint8_t>((header.frame_control >> 2) & 0x03u);
}

std::uint8_t frame_subtype(const mac_header& header) {
    return static_cast<std::uint8_t>((header.frame_control >> 4) & 0x0fu);
}

bool frame_is_protected(const mac_header& header) {
    return (header.frame_control & 0x4000u) != 0;
}

bool parse_mac_header(const bytes& frame, mac_header& header, error_code& error) {
    if (frame.size() < kMacHeaderSize) {
        error = error_code::malformed_frame;
        return false;
    }

    header.frame_control = read_le16(frame.data());
    header.duration = read_le16(frame.data() + 2);
    std::copy(frame.begin() + 4, frame.begin() + 10, header.address1.begin());
    std::copy(frame.begin() + 10, frame.begin() + 16, header.address2.begin());
    std::copy(frame.begin() + 16, frame.begin() + 22, header.address3.begin());
    header.sequence_control = read_le16(frame.data() + 22);
    error = error_code::ok;
    return true;
}

bool parse_ccmp_header(const byte header[kCcmpHeaderSize],
                       ccmp_header_info& info,
                       error_code& error) {
    if (header == nullptr) {
        error = error_code::bad_ccmp_header;
        return false;
    }

    info.key_identifier_byte = header[3];
    info.extended_iv = (header[3] & 0x20u) != 0;
    info.key_index = static_cast<std::uint8_t>((header[3] >> 6) & 0x03u);

    if (!info.extended_iv) {
        error = error_code::ext_iv_missing;
        return false;
    }

    info.packet_number =
        static_cast<std::uint64_t>(header[0]) |
        (static_cast<std::uint64_t>(header[1]) << 8) |
        (static_cast<std::uint64_t>(header[4]) << 16) |
        (static_cast<std::uint64_t>(header[5]) << 24) |
        (static_cast<std::uint64_t>(header[6]) << 32) |
        (static_cast<std::uint64_t>(header[7]) << 40);

    error = error_code::ok;
    return true;
}

std::array<byte, kCcmpHeaderSize> make_ccmp_header(std::uint64_t packet_number,
                                                    std::uint8_t key_index) {
    std::array<byte, kCcmpHeaderSize> header{};
    header[0] = static_cast<byte>(packet_number & 0xffu);
    header[1] = static_cast<byte>((packet_number >> 8) & 0xffu);
    header[2] = 0;
    header[3] = static_cast<byte>(0x20u | ((key_index & 0x03u) << 6));
    header[4] = static_cast<byte>((packet_number >> 16) & 0xffu);
    header[5] = static_cast<byte>((packet_number >> 24) & 0xffu);
    header[6] = static_cast<byte>((packet_number >> 32) & 0xffu);
    header[7] = static_cast<byte>((packet_number >> 40) & 0xffu);
    return header;
}

std::array<byte, kMacHeaderSize> build_unicast_aad(const std::array<byte, kMacHeaderSize>& header) {
    std::array<byte, kMacHeaderSize> aad = header;

    std::uint16_t frame_control = read_le16(aad.data());
    frame_control &= static_cast<std::uint16_t>(
        ~(static_cast<std::uint16_t>(1u << 11) |
          static_cast<std::uint16_t>(1u << 12) |
          static_cast<std::uint16_t>(1u << 13)));
    write_le16(aad.data(), frame_control);

    aad[22] = static_cast<byte>(aad[22] & 0x0fu);
    aad[23] = 0;
    return aad;
}

ccm_nonce build_management_nonce(const mac_address& transmitter, std::uint64_t packet_number) {
    ccm_nonce nonce{};
    nonce[0] = 0x10;
    std::copy(transmitter.begin(), transmitter.end(), nonce.begin() + 1);
    for (std::size_t i = 0; i < 6; ++i) {
        nonce[7 + i] = static_cast<byte>((packet_number >> (40 - 8 * i)) & 0xffu);
    }
    return nonce;
}

bool protect_unicast_management(const aes_key& key,
                                const bytes& mac_header24,
                                const bytes& management_body,
                                std::uint64_t packet_number,
                                bytes& protected_frame,
                                error_code& error,
                                std::uint8_t ccmp_key_index) {
    if (mac_header24.size() != kMacHeaderSize) {
        error = error_code::invalid_mac_header;
        return false;
    }
    if (packet_number >= kMax48BitSequence || management_body.size() > 0xffffu) {
        error = error_code::sequence_exhausted;
        return false;
    }

    std::array<byte, kMacHeaderSize> wire_header{};
    std::copy(mac_header24.begin(), mac_header24.end(), wire_header.begin());
    wire_header[1] = static_cast<byte>(wire_header[1] | 0x40u);

    const auto aad = build_unicast_aad(wire_header);
    const ccm_nonce nonce = build_management_nonce(
        mac_address{wire_header[10], wire_header[11], wire_header[12],
                    wire_header[13], wire_header[14], wire_header[15]},
        packet_number);
    const auto ccmp_header = make_ccmp_header(packet_number, ccmp_key_index);
    const bytes aad_bytes(aad.begin(), aad.end());

    bytes ciphertext;
    bytes encrypted_tag;
    if (!ccm_seal_128(key, nonce, aad_bytes, management_body, ciphertext, encrypted_tag)) {
        error = error_code::invalid_argument;
        return false;
    }

    protected_frame.clear();
    protected_frame.reserve(wire_header.size() + ccmp_header.size() +
                            ciphertext.size() + encrypted_tag.size());
    protected_frame.insert(protected_frame.end(), wire_header.begin(), wire_header.end());
    protected_frame.insert(protected_frame.end(), ccmp_header.begin(), ccmp_header.end());
    protected_frame.insert(protected_frame.end(), ciphertext.begin(), ciphertext.end());
    protected_frame.insert(protected_frame.end(), encrypted_tag.begin(), encrypted_tag.end());

    error = error_code::ok;
    return true;
}

bool open_unicast_management(const aes_key& key,
                            const bytes& protected_frame,
                            bytes& management_body,
                            ccmp_header_info& ccmp_info,
                            error_code& error) {
    if (protected_frame.size() < kMacHeaderSize + kCcmpHeaderSize + kCcmpMicSize) {
        error = error_code::malformed_frame;
        return false;
    }
    if ((protected_frame[1] & 0x40u) == 0) {
        error = error_code::protected_bit_required;
        return false;
    }

    if (!parse_ccmp_header(protected_frame.data() + kMacHeaderSize, ccmp_info, error)) {
        return false;
    }

    std::array<byte, kMacHeaderSize> header{};
    std::copy(protected_frame.begin(), protected_frame.begin() + kMacHeaderSize, header.begin());
    const auto aad = build_unicast_aad(header);
    const mac_address transmitter{
        protected_frame[10], protected_frame[11], protected_frame[12],
        protected_frame[13], protected_frame[14], protected_frame[15]
    };
    const ccm_nonce nonce = build_management_nonce(transmitter, ccmp_info.packet_number);
    const bytes aad_bytes(aad.begin(), aad.end());

    const std::size_t ciphertext_offset = kMacHeaderSize + kCcmpHeaderSize;
    const std::size_t tag_offset = protected_frame.size() - kCcmpMicSize;
    const bytes ciphertext(protected_frame.begin() + ciphertext_offset,
                           protected_frame.begin() + tag_offset);
    const bytes encrypted_tag(protected_frame.begin() + tag_offset, protected_frame.end());

    bytes plaintext;
    if (!ccm_open_128(key, nonce, aad_bytes, ciphertext, encrypted_tag, plaintext)) {
        error = error_code::ccm_authentication_failed;
        return false;
    }

    management_body = std::move(plaintext);
    error = error_code::ok;
    return true;
}

bool parse_mmie_frame(const bytes& frame, mmie_info& info, error_code& error) {
    if (frame.size() < kMacHeaderSize + kMmieSize) {
        error = error_code::malformed_frame;
        return false;
    }

    const std::size_t tail_offset = frame.size() - kMmieSize;
    if (frame[tail_offset] == kMmieElementId && frame[tail_offset + 1] != kMmieLength) {
        error = error_code::bad_mmie_length;
        return false;
    }

    const bool tail_is_well_formed =
        frame[tail_offset] == kMmieElementId && frame[tail_offset + 1] == kMmieLength;

    if (tail_is_well_formed) {
        std::size_t earlier_mmie_count = 0;
        for (std::size_t offset = kMacHeaderSize; offset < tail_offset; ++offset) {
            if (frame[offset] == kMmieElementId && frame[offset + 1] == kMmieLength &&
                offset + kMmieSize <= frame.size()) {
                ++earlier_mmie_count;
            }
        }
        if (earlier_mmie_count != 0) {
            error = error_code::duplicate_mmie;
            return false;
        }

        info = mmie_info{};
        info.offset = tail_offset;
        info.key_id = read_le16(frame.data() + tail_offset + 2);
        info.ipn = read_le48(frame.data() + tail_offset + 4);
        std::copy(frame.begin() + tail_offset + kMmieMicOffset,
                  frame.begin() + tail_offset + kMmieSize,
                  info.mic.begin());
        error = error_code::ok;
        return true;
    }

    for (std::size_t offset = kMacHeaderSize; offset + 2 <= frame.size(); ++offset) {
        if (frame[offset] != kMmieElementId) {
            continue;
        }
        const std::size_t element_length = frame[offset + 1];
        if (offset + 2 + element_length > frame.size()) {
            continue;
        }
        if (offset + 2 + element_length == frame.size() && element_length != kMmieLength) {
            error = error_code::bad_mmie_length;
        } else {
            error = error_code::mmie_not_at_tail;
        }
        return false;
    }
    error = error_code::bad_mmie;
    return false;
}

std::array<byte, kMmieSize> make_mmie(std::uint16_t key_id,
                                      std::uint64_t ipn,
                                      const truncated_mic& mic) {
    std::array<byte, kMmieSize> mmie{};
    mmie[0] = kMmieElementId;
    mmie[1] = kMmieLength;
    write_le16(mmie.data() + 2, key_id);
    write_le48(mmie.data() + 4, ipn);
    std::copy(mic.begin(), mic.end(), mmie.begin() + kMmieMicOffset);
    return mmie;
}

bytes build_bip_input(const bytes& frame, std::size_t mmie_offset) {
    bytes input;
    input.reserve(2 + 3 * 6 + (frame.size() - kMacHeaderSize));

    byte masked_fc[2] = {frame[0], static_cast<byte>(frame[1] & 0xc7u)};
    std::uint16_t frame_control = read_le16(frame.data());
    frame_control &= static_cast<std::uint16_t>(
        ~(static_cast<std::uint16_t>(1u << 11) |
          static_cast<std::uint16_t>(1u << 12) |
          static_cast<std::uint16_t>(1u << 13)));
    write_le16(masked_fc, frame_control);
    input.insert(input.end(), masked_fc, masked_fc + 2);

    input.insert(input.end(), frame.begin() + 4, frame.begin() + 22);
    input.insert(input.end(), frame.begin() + kMacHeaderSize, frame.end());

    const std::size_t mic_in_input = mmie_offset + 6;
    std::fill(input.begin() + static_cast<std::ptrdiff_t>(mic_in_input),
              input.begin() + static_cast<std::ptrdiff_t>(mic_in_input + kCcmpMicSize),
              byte{0});
    return input;
}

bool compute_bip_mic(const aes_key& key,
                     const bytes& frame,
                     std::size_t mmie_offset,
                     truncated_mic& mic) {
    const bytes input = build_bip_input(frame, mmie_offset);
    const bytes mac = aes_cmac_128(key, input);
    if (mac.size() != 16) {
        return false;
    }
    std::copy(mac.begin(), mac.begin() + kCcmpMicSize, mic.begin());
    return true;
}

bool protect_broadcast_management(const aes_key& key,
                                 std::uint16_t key_id,
                                 std::uint64_t ipn,
                                 const bytes& mac_header24,
                                 const bytes& management_body,
                                 bytes& protected_frame,
                                 error_code& error) {
    if (mac_header24.size() != kMacHeaderSize) {
        error = error_code::invalid_mac_header;
        return false;
    }
    if (key_id != kIgTkKeyIdPrimary && key_id != kIgTkKeyIdSecondary) {
        error = error_code::invalid_igtk_key_id;
        return false;
    }
    if (ipn >= kMax48BitSequence) {
        error = error_code::sequence_exhausted;
        return false;
    }

    const truncated_mic zero_mic{};
    const auto zero_mmie = make_mmie(key_id, ipn, zero_mic);
    bytes frame_with_zero_mic;
    frame_with_zero_mic.reserve(kMacHeaderSize + management_body.size() + kMmieSize);
    frame_with_zero_mic.insert(frame_with_zero_mic.end(), mac_header24.begin(), mac_header24.end());
    frame_with_zero_mic.insert(frame_with_zero_mic.end(), management_body.begin(), management_body.end());
    frame_with_zero_mic.insert(frame_with_zero_mic.end(), zero_mmie.begin(), zero_mmie.end());

    const std::size_t mmie_offset = kMacHeaderSize + management_body.size();
    truncated_mic mic{};
    if (!compute_bip_mic(key, frame_with_zero_mic, mmie_offset, mic)) {
        error = error_code::bip_authentication_failed;
        return false;
    }

    const auto mmie = make_mmie(key_id, ipn, mic);
    protected_frame.clear();
    protected_frame.reserve(frame_with_zero_mic.size());
    protected_frame.insert(protected_frame.end(), mac_header24.begin(), mac_header24.end());
    protected_frame.insert(protected_frame.end(), management_body.begin(), management_body.end());
    protected_frame.insert(protected_frame.end(), mmie.begin(), mmie.end());

    error = error_code::ok;
    return true;
}

std::uint16_t system_random_u16() {
    std::random_device random_device;
    std::mt19937 generator(static_cast<std::uint32_t>(random_device()));
    return static_cast<std::uint16_t>(generator());
}

pmf_session::pmf_session(mac_address peer_address,
                         mac_address local_bssid,
                         aes_key pairwise_key,
                         random_u16_source random_source,
                         sa_query_config config)
    : peer_address_(peer_address),
      local_bssid_(local_bssid),
      pairwise_key_(pairwise_key),
      random_source_(random_source ? std::move(random_source)
                                   : random_u16_source([] { return system_random_u16(); })),
      config_(config) {}

association_state pmf_session::state() const noexcept {
    return state_;
}

std::uint64_t pmf_session::last_accepted_pn() const noexcept {
    return last_accepted_pn_;
}

std::uint64_t pmf_session::transmit_pn() const noexcept {
    return transmit_pn_;
}

std::uint16_t pmf_session::pending_transaction_id() const noexcept {
    return transaction_id_;
}

bool pmf_session::has_pending_sa_query() const noexcept {
    return sa_query_pending_;
}

void pmf_session::set_transmit_pn(std::uint64_t packet_number) {
    transmit_pn_ = packet_number;
}

void pmf_session::confirm_release() {
    sa_query_pending_ = false;
    state_ = association_state::released;
}

bytes pmf_session::sa_query_request_body(std::uint16_t transaction_id) {
    return bytes{kSaQueryCategory, kSaQueryRequestAction,
                 static_cast<byte>(transaction_id & 0xffu),
                 static_cast<byte>((transaction_id >> 8) & 0xffu)};
}

bytes pmf_session::sa_query_response_body(std::uint16_t transaction_id) {
    return bytes{kSaQueryCategory, kSaQueryResponseAction,
                 static_cast<byte>(transaction_id & 0xffu),
                 static_cast<byte>((transaction_id >> 8) & 0xffu)};
}

frame_result pmf_session::make_result(error_code status,
                                      disposition action,
                                      const std::string& message) {
    frame_result result;
    result.status = status;
    result.action = action;
    result.state = state_;
    result.message = message;
    return result;
}

frame_result pmf_session::start_sa_query(const bytes& suspicious_frame, std::uint64_t now_ms) {
    (void)suspicious_frame;

    if (transmit_pn_ >= kMax48BitSequence) {
        return make_result(error_code::sequence_exhausted, disposition::ignored,
                           error_text(error_code::sequence_exhausted));
    }

    const std::uint16_t transaction_id = random_source_();
    const bytes request_body = sa_query_request_body(transaction_id);

    bytes header(kMacHeaderSize, 0);
    header[0] = static_cast<byte>(static_cast<unsigned>(kManagementSubtypeAction) << 4);
    header[1] = 0x00;
    write_le16(header.data() + 2, 0);
    std::copy(peer_address_.begin(), peer_address_.end(), header.begin() + 4);
    std::copy(local_bssid_.begin(), local_bssid_.end(), header.begin() + 10);
    std::copy(local_bssid_.begin(), local_bssid_.end(), header.begin() + 16);
    write_le16(header.data() + 22, 0);

    bytes outbound;
    error_code error = error_code::ok;
    if (!protect_unicast_management(pairwise_key_, header, request_body,
                                    transmit_pn_, outbound, error)) {
        return make_result(error, disposition::ignored, error_text(error));
    }

    ++transmit_pn_;
    sa_query_pending_ = true;
    transaction_id_ = transaction_id;
    query_deadline_ms_ = now_ms + config_.timeout_ms;
    state_ = association_state::sa_query_pending;

    frame_result result = make_result(error_code::ok, disposition::sa_query_started,
                                      "plaintext robust management frame intercepted");
    result.outbound = std::move(outbound);
    result.transaction_id = transaction_id;
    return result;
}

frame_result pmf_session::handle_protected_frame(const bytes& frame, std::uint64_t now_ms) {
    ccmp_header_info ccmp_info{};
    bytes body;
    error_code error = error_code::ok;
    if (!open_unicast_management(pairwise_key_, frame, body, ccmp_info, error)) {
        return make_result(error, disposition::ignored, error_text(error));
    }

    if (has_accepted_pn_ && ccmp_info.packet_number <= last_accepted_pn_) {
        return make_result(error_code::replay_sequence, disposition::ignored,
                           error_text(error_code::replay_sequence));
    }

    last_accepted_pn_ = ccmp_info.packet_number;
    has_accepted_pn_ = true;

    const std::uint8_t subtype = static_cast<std::uint8_t>((frame[0] >> 4) & 0x0fu);
    const bool is_teardown = subtype == kManagementSubtypeDisassociation ||
                             subtype == kManagementSubtypeDeauthentication;
    disposition action = is_teardown
        ? disposition::authenticated_teardown
        : disposition::protected_frame_accepted;

    frame_result result = make_result(error_code::ok, action,
                                      is_teardown ? "authenticated deauthentication/disassociation"
                                                 : "authenticated robust management frame");
    result.body = std::move(body);
    result.sequence = ccmp_info.packet_number;

    if (result.body.size() >= 4 && result.body[0] == kSaQueryCategory) {
        const std::uint8_t action_code = result.body[1];
        const std::uint16_t transaction_id = read_le16(result.body.data() + 2);
        result.transaction_id = transaction_id;

        if (action_code == kSaQueryResponseAction) {
            if (sa_query_pending_ && transaction_id_ == transaction_id &&
                now_ms < query_deadline_ms_) {
                sa_query_pending_ = false;
                state_ = association_state::pmf_active;
                result.action = disposition::sa_query_response_matched;
                result.status = error_code::ok;
                result.message = "matching encrypted SA Query Response received";
                result.state = state_;
                return result;
            }
            if (sa_query_pending_ && transaction_id_ != transaction_id) {
                result.status = error_code::sa_query_transaction_mismatch;
                result.action = disposition::sa_query_response_mismatch;
                result.message = "SA Query transaction ID mismatch";
                return result;
            }
        }
    }

    return result;
}

frame_result pmf_session::handle_frame(const bytes& frame, std::uint64_t now_ms) {
    mac_header header{};
    error_code error = error_code::ok;
    if (!parse_mac_header(frame, header, error)) {
        return make_result(error, disposition::ignored, error_text(error));
    }

    if (frame_is_protected(header)) {
        return handle_protected_frame(frame, now_ms);
    }

    const bool management_type = frame_type(header) == 0;
    const std::uint8_t subtype = frame_subtype(header);
    const bool trigger_subtype =
        subtype == kManagementSubtypeDisassociation ||
        subtype == kManagementSubtypeDeauthentication ||
        subtype == kManagementSubtypeAssociationRequest;
    const bool unicast_destination = (header.address1[0] & 0x01u) == 0;
    const bool same_peer = header.address2 == peer_address_;

    if (!management_type || !trigger_subtype || !unicast_destination || !same_peer) {
        return make_result(error_code::ok, disposition::ignored,
                           "plaintext frame is not a PMF SA Query trigger");
    }

    if (state_ == association_state::sa_query_pending) {
        return make_result(error_code::ok, disposition::sa_query_already_pending,
                           "SA Query is already pending");
    }
    if (state_ != association_state::pmf_active) {
        return make_result(error_code::ok, disposition::ignored,
                           "session is not PMF_ACTIVE");
    }

    return start_sa_query(frame, now_ms);
}

frame_result pmf_session::poll(std::uint64_t now_ms) {
    if (state_ != association_state::sa_query_pending || !sa_query_pending_) {
        return make_result(error_code::ok, disposition::ignored,
                           "no SA Query is pending");
    }

    if (now_ms >= query_deadline_ms_) {
        sa_query_pending_ = false;
        state_ = association_state::release_pending;
        return make_result(error_code::ok, disposition::timeout_release_required,
                           "SA Query timed out without a matching encrypted response");
    }

    return make_result(error_code::ok, disposition::ignored, "SA Query still pending");
}

bool igtk_store::valid_key_id(std::uint16_t key_id) {
    return key_id == kIgTkKeyIdPrimary || key_id == kIgTkKeyIdSecondary;
}

igtk_store::slot& igtk_store::slot_for(std::uint16_t key_id) {
    return slots_[key_id];
}

const igtk_store::slot& igtk_store::slot_for(std::uint16_t key_id) const {
    return slots_[key_id];
}

error_code igtk_store::install(std::uint16_t key_id, const aes_key& key) {
    if (!valid_key_id(key_id)) {
        return error_code::invalid_igtk_key_id;
    }
    slot& target = slot_for(key_id);
    target.key = key;
    target.installed = true;
    target.retired = false;
    target.has_accepted_ipn = false;
    target.last_accepted_ipn = 0;
    target.next_transmit_ipn = 1;
    return error_code::ok;
}

error_code igtk_store::retire(std::uint16_t key_id) {
    if (!valid_key_id(key_id)) {
        return error_code::invalid_igtk_key_id;
    }
    slot& target = slot_for(key_id);
    if (!target.installed) {
        return error_code::igtk_slot_missing;
    }
    target.retired = true;
    return error_code::ok;
}

error_code igtk_store::rotate(std::uint16_t new_key_id, const aes_key& new_key) {
    const error_code install_error = install(new_key_id, new_key);
    if (install_error != error_code::ok) {
        return install_error;
    }
    const std::uint16_t old_key_id =
        new_key_id == kIgTkKeyIdPrimary ? kIgTkKeyIdSecondary : kIgTkKeyIdPrimary;
    slot& old_slot = slot_for(old_key_id);
    if (old_slot.installed) {
        old_slot.retired = true;
    }
    return error_code::ok;
}

bool igtk_store::installed(std::uint16_t key_id) const {
    return valid_key_id(key_id) && slot_for(key_id).installed;
}

bool igtk_store::retired(std::uint16_t key_id) const {
    return valid_key_id(key_id) && slot_for(key_id).retired;
}

std::uint64_t igtk_store::last_accepted_ipn(std::uint16_t key_id) const {
    return valid_key_id(key_id) ? slot_for(key_id).last_accepted_ipn : 0;
}

error_code igtk_store::protect_next(std::uint16_t key_id,
                                    const bytes& mac_header24,
                                    const bytes& management_body,
                                    bytes& output_frame) {
    if (!valid_key_id(key_id)) {
        return error_code::invalid_igtk_key_id;
    }
    slot& target = slot_for(key_id);
    if (!target.installed) {
        return error_code::igtk_slot_missing;
    }
    if (target.retired) {
        return error_code::igtk_slot_retired;
    }
    if (target.next_transmit_ipn >= kMax48BitSequence) {
        return error_code::sequence_exhausted;
    }

    error_code error = error_code::ok;
    if (!protect_broadcast_management(target.key, key_id, target.next_transmit_ipn,
                                      mac_header24, management_body, output_frame, error)) {
        return error;
    }
    ++target.next_transmit_ipn;
    return error_code::ok;
}

error_code igtk_store::verify(const bytes& frame,
                              std::uint64_t& accepted_ipn,
                              bytes* management_body) {
    mmie_info info{};
    error_code error = error_code::ok;
    if (!parse_mmie_frame(frame, info, error)) {
        return error;
    }
    if (!valid_key_id(info.key_id)) {
        return error_code::invalid_igtk_key_id;
    }

    slot& target = slot_for(info.key_id);
    if (!target.installed) {
        return error_code::igtk_slot_missing;
    }
    if (target.retired) {
        return error_code::igtk_slot_retired;
    }
    if (target.has_accepted_ipn && info.ipn <= target.last_accepted_ipn) {
        return error_code::replay_sequence;
    }

    truncated_mic calculated_mic{};
    if (!compute_bip_mic(target.key, frame, info.offset, calculated_mic)) {
        return error_code::bip_authentication_failed;
    }
    if (!constant_time_equal(calculated_mic.data(), info.mic.data(), kCcmpMicSize)) {
        return error_code::bip_authentication_failed;
    }

    target.has_accepted_ipn = true;
    target.last_accepted_ipn = info.ipn;
    accepted_ipn = info.ipn;

    if (management_body != nullptr) {
        management_body->assign(frame.begin() + kMacHeaderSize, frame.begin() + info.offset);
    }
    return error_code::ok;
}

} // namespace pmf

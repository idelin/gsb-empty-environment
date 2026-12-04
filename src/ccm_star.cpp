#include "isa100/ccm_star.hpp"
#include "isa100/aes128.hpp"

namespace isa100 {

namespace {

constexpr std::uint16_t kLengthFieldBytes = 2; // L = 2 -> 13-byte nonce

bool valid_mic_length(std::size_t mic_len) {
    return mic_len == 0 || mic_len == 4 || mic_len == 8 || mic_len == 16;
}

// CCM counter block A_i: flags = L-1 = 0x01, then the 13-byte nonce,
// then the counter encoded in L = 2 big-endian octets.
std::array<Byte, kAesBlockBytes> counter_block(const std::array<Byte, kNonceBytes>& nonce,
                                               std::uint16_t counter) {
    std::array<Byte, kAesBlockBytes> block{};
    block[0] = static_cast<Byte>(kLengthFieldBytes - 1);
    for (std::size_t i = 0; i < kNonceBytes; ++i) {
        block[1 + i] = nonce[i];
    }
    put_be16(block.data() + 1 + kNonceBytes, counter);
    return block;
}

Byte b0_flags(ByteSpan aad, std::size_t mic_len) {
    Byte flags = static_cast<Byte>(kLengthFieldBytes - 1); // L - 1
    if (!aad.empty()) {
        flags = static_cast<Byte>(flags | 0x40u); // Adata
    }
    if (mic_len >= 4) {
        const Byte mic_field = static_cast<Byte>((mic_len - 2) / 2);
        flags = static_cast<Byte>(flags | static_cast<Byte>(mic_field << 3));
    }
    return flags;
}

// Append the RFC 3610 AAD length encoding, the AAD itself and zero padding
// so the whole AAD region is a multiple of the AES block size.
void append_formatted_aad(Bytes& mac_input, ByteSpan aad) {
    if (aad.empty()) {
        return;
    }
    const std::size_t length = aad.size();
    if (length < 0xFF00u) { // 2^16 - 2^8
        mac_input.push_back(0x00);
        mac_input.push_back(static_cast<Byte>(length & 0xFFu));
    } else if (length <= 0xFFFFFFFFu) {
        mac_input.push_back(0xFF);
        mac_input.push_back(0xFE);
        const Byte prefix[4] = {
            static_cast<Byte>((length >> 24) & 0xFFu),
            static_cast<Byte>((length >> 16) & 0xFFu),
            static_cast<Byte>((length >> 8) & 0xFFu),
            static_cast<Byte>(length & 0xFFu),
        };
        mac_input.insert(mac_input.end(), prefix, prefix + 4);
    } else {
        mac_input.push_back(0xFF);
        mac_input.push_back(0xFF);
        const Byte prefix[8] = {
            static_cast<Byte>((length >> 56) & 0xFFu),
            static_cast<Byte>((length >> 48) & 0xFFu),
            static_cast<Byte>((length >> 40) & 0xFFu),
            static_cast<Byte>((length >> 32) & 0xFFu),
            static_cast<Byte>((length >> 24) & 0xFFu),
            static_cast<Byte>((length >> 16) & 0xFFu),
            static_cast<Byte>((length >> 8) & 0xFFu),
            static_cast<Byte>(length & 0xFFu),
        };
        mac_input.insert(mac_input.end(), prefix, prefix + 8);
    }
    mac_input.insert(mac_input.end(), aad.begin(), aad.end());
    while (mac_input.size() % kAesBlockBytes != 0) {
        mac_input.push_back(0);
    }
}

Bytes ctr_transform(ByteSpan data, const Aes128& aes,
                   const std::array<Byte, kNonceBytes>& nonce,
                   std::uint16_t first_counter) {
    Bytes output(data.size());
    for (std::size_t offset = 0; offset < data.size(); offset += kAesBlockBytes) {
        const std::uint16_t counter =
            static_cast<std::uint16_t>(first_counter + static_cast<std::uint16_t>(offset / kAesBlockBytes));
        const std::array<Byte, kAesBlockBytes> keystream = aes.encrypt_block(counter_block(nonce, counter));
        const std::size_t chunk = std::min(kAesBlockBytes, data.size() - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<Byte>(data[offset + i] ^ keystream[i]);
        }
    }
    return output;
}

// CBC-MAC over B0 || formatted AAD || padded message, then mask the final
// block with AES(A0) and truncate to mic_len.
Bytes compute_mic(const CcmStarParams& params, const Aes128& aes, ByteSpan message) {
    Bytes mac_input;
    mac_input.reserve(kAesBlockBytes + params.aad.size() + message.size() + 32);

    std::array<Byte, kAesBlockBytes> b0{};
    b0[0] = b0_flags(params.aad, params.mic_len);
    for (std::size_t i = 0; i < kNonceBytes; ++i) {
        b0[1 + i] = params.nonce[i];
    }
    put_be16(b0.data() + 1 + kNonceBytes, static_cast<std::uint16_t>(message.size()));
    mac_input.insert(mac_input.end(), b0.begin(), b0.end());

    append_formatted_aad(mac_input, params.aad);
    mac_input.insert(mac_input.end(), message.begin(), message.end());
    while (mac_input.size() % kAesBlockBytes != 0) {
        mac_input.push_back(0);
    }

    std::array<Byte, kAesBlockBytes> mac{};
    for (std::size_t offset = 0; offset < mac_input.size(); offset += kAesBlockBytes) {
        std::array<Byte, kAesBlockBytes> block{};
        for (std::size_t i = 0; i < kAesBlockBytes; ++i) {
            block[i] = static_cast<Byte>(mac[i] ^ mac_input[offset + i]);
        }
        mac = aes.encrypt_block(block);
    }

    const std::array<Byte, kAesBlockBytes> mask = aes.encrypt_block(counter_block(params.nonce, 0));
    Bytes mic(params.mic_len);
    for (std::size_t i = 0; i < params.mic_len; ++i) {
        mic[i] = static_cast<Byte>(mac[i] ^ mask[i]);
    }
    return mic;
}

Status validate_params(const CcmStarParams& params, std::size_t message_length) {
    if (!valid_mic_length(params.mic_len)) {
        return Status::failure(ErrorCode::InvalidArgument, "CCM* MIC length must be 0, 4, 8 or 16 bytes");
    }
    if (message_length > 0xFFFFu) {
        return Status::failure(ErrorCode::LengthOutOfBounds, "CCM* L=2 frames cannot exceed 65535 octets");
    }
    return Status::success();
}

} // namespace

Result<Bytes> ccm_star_compute_mic(const CcmStarParams& params, ByteSpan message) {
    Status validation = validate_params(params, message.size());
    if (!validation.ok()) {
        return Result<Bytes>(validation);
    }
    Aes128 aes(params.key);
    return compute_mic(params, aes, message);
}

Result<Bytes> ccm_star_seal(const CcmStarParams& params, ByteSpan plaintext) {
    Status validation = validate_params(params, plaintext.size());
    if (!validation.ok()) {
        return Result<Bytes>(validation);
    }

    Aes128 aes(params.key);
    Bytes protected_data;
    if (params.encrypt_payload) {
        protected_data = ctr_transform(plaintext, aes, params.nonce, /*first_counter=*/1);
    } else {
        protected_data.assign(plaintext.begin(), plaintext.end());
    }

    Bytes output = std::move(protected_data);
    if (params.mic_len > 0) {
        // CCM authenticates the plaintext message; payload encryption is a
        // separate CTR layer over counters A1..An.
        Bytes mic = compute_mic(params, aes, plaintext);
        output.insert(output.end(), mic.begin(), mic.end());
    }
    return Result<Bytes>(std::move(output));
}

Result<Bytes> ccm_star_open(const CcmStarParams& params, ByteSpan protected_with_mic) {
    Status validation = validate_params(params, protected_with_mic.size());
    if (!validation.ok()) {
        return Result<Bytes>(validation);
    }
    if (protected_with_mic.size() < params.mic_len) {
        return Result<Bytes>(Status::failure(ErrorCode::TruncatedFrame,
                                            "frame is shorter than the declared MIC"));
    }

    const std::size_t protected_length = protected_with_mic.size() - params.mic_len;
    ByteSpan protected_data = protected_with_mic.subspan(0, protected_length);
    ByteSpan received_mic = params.mic_len == 0
                               ? ByteSpan{}
                               : protected_with_mic.subspan(protected_length, params.mic_len);

    Aes128 aes(params.key);
    Bytes plaintext;
    if (params.encrypt_payload) {
        plaintext = ctr_transform(protected_data, aes, params.nonce, /*first_counter=*/1);
    } else {
        plaintext.assign(protected_data.begin(), protected_data.end());
    }

    if (params.mic_len > 0) {
        Bytes expected_mic = compute_mic(params, aes, ByteSpan(plaintext));
        if (!constant_time_equal(received_mic, ByteSpan(expected_mic))) {
            return Result<Bytes>(Status::failure(ErrorCode::MicInvalid,
                                                 "CCM* MIC verification failed"));
        }
    }
    return Result<Bytes>(std::move(plaintext));
}

} // namespace isa100

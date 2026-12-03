#include "eap_aka_prime/crypto.hpp"
#include "eap_aka_prime/frame.hpp"

#include <cstring>

namespace eapaka {

Status hmac_sha256(const HmacSha256Fn& hmac, ByteView key, ByteView message,
                  FixedBytes<32>& digest) {
    if (!hmac) {
        return Status::failure(Error::CallbackFailed, "HMAC-SHA-256 callback is not installed");
    }
    if (key.size == 0 || message.size == 0) {
        return Status::failure(Error::InvalidArgument, "HMAC key and message must be non-empty");
    }
    if (!hmac(key, message, digest)) {
        return Status::failure(Error::CallbackFailed, "HMAC-SHA-256 callback failed");
    }
    return Status::success();
}

namespace {

Bytes build_ck_ik_seed(ByteView network_name, ByteView sqn_xor_ak) {
    Bytes seed;
    seed.reserve(1 + network_name.size + 2 + 6 + 2);
    seed.push_back(0x20);
    seed.insert(seed.end(), network_name.data, network_name.data + network_name.size);

    FixedBytes<2> network_length{};
    store_be16(network_length.data(), static_cast<std::uint16_t>(network_name.size));
    seed.insert(seed.end(), network_length.begin(), network_length.end());

    seed.insert(seed.end(), sqn_xor_ak.data, sqn_xor_ak.data + sqn_xor_ak.size);

    FixedBytes<2> sqn_length{};
    store_be16(sqn_length.data(), static_cast<std::uint16_t>(sqn_xor_ak.size));
    seed.insert(seed.end(), sqn_length.begin(), sqn_length.end());
    return seed;
}

Bytes prf_prime(const HmacSha256Fn& hmac, ByteView key, ByteView seed,
                std::size_t output_length) {
    Bytes output;
    output.reserve(output_length + 32);
    FixedBytes<32> previous{};

    for (std::uint8_t counter = 1; output.size() < output_length; ++counter) {
        Bytes message;
        if (counter == 1) {
            message = Bytes(seed.data, seed.data + seed.size);
        } else {
            message.reserve(previous.size() + seed.size + 1);
            message.insert(message.end(), previous.begin(), previous.end());
            message.insert(message.end(), seed.data, seed.data + seed.size);
        }
        message.push_back(counter);

        FixedBytes<32> block{};
        Status status = hmac_sha256(hmac, key, ByteView{message}, block);
        if (!status.ok()) {
            return {};
        }
        output.insert(output.end(), block.begin(), block.end());
        previous = block;
    }
    output.resize(output_length);
    return output;
}

}  // namespace

Status derive_aka_prime_keys(const HmacSha256Fn& hmac,
                             const DeriveKeysRequest& request, KeyMaterial& keys) {
    if (!hmac) {
        return Status::failure(Error::CallbackFailed, "HMAC-SHA-256 callback is not installed");
    }
    if (request.network_name.size == 0 || request.network_name.size > 0xffff) {
        return Status::failure(Error::InvalidKdfInput, "network name must be 1..65535 bytes");
    }
    if (request.sqn_xor_ak.size != 6) {
        return Status::failure(Error::InvalidAutnLength, "SQN XOR AK must be exactly 6 bytes");
    }
    if (request.identity.size == 0) {
        return Status::failure(Error::InvalidArgument, "peer identity is required for MK derivation");
    }
    if (request.kdf != 1 && request.kdf != 2) {
        return Status::failure(Error::UnsupportedKdf, "only KDF 1 and policy KDF 2 are supported");
    }

    Bytes ck_ik;
    ck_ik.reserve(32);
    ck_ik.insert(ck_ik.end(), request.ck.begin(), request.ck.end());
    ck_ik.insert(ck_ik.end(), request.ik.begin(), request.ik.end());

    const Bytes ck_ik_seed = build_ck_ik_seed(request.network_name, request.sqn_xor_ak);
    FixedBytes<32> ck_ik_prime_digest{};
    Status status = hmac_sha256(hmac, ByteView{ck_ik}, ByteView{ck_ik_seed},
                                ck_ik_prime_digest);
    if (!status.ok()) {
        return status;
    }

    keys = KeyMaterial{};
    keys.kdf = request.kdf;
    std::copy(ck_ik_prime_digest.begin(), ck_ik_prime_digest.begin() + 16,
              keys.ck_prime.begin());
    std::copy(ck_ik_prime_digest.begin() + 16, ck_ik_prime_digest.end(),
              keys.ik_prime.begin());

    const char* label = request.kdf == 1 ? "EAP-AKA'" : "EAP-AKA'-KDF-2";
    Bytes prf_seed;
    prf_seed.insert(prf_seed.end(), label, label + std::strlen(label));
    prf_seed.insert(prf_seed.end(), request.identity.data,
                    request.identity.data + request.identity.size);

    Bytes ik_prime_ck_prime;
    ik_prime_ck_prime.reserve(32);
    ik_prime_ck_prime.insert(ik_prime_ck_prime.end(), keys.ik_prime.begin(),
                             keys.ik_prime.end());
    ik_prime_ck_prime.insert(ik_prime_ck_prime.end(), keys.ck_prime.begin(),
                             keys.ck_prime.end());

    keys.mk = prf_prime(hmac, ByteView{ik_prime_ck_prime}, ByteView{prf_seed}, 208);
    if (keys.mk.size() != 208) {
        return Status::failure(Error::CallbackFailed, "PRF' did not produce 208 bytes");
    }

    std::copy(keys.mk.begin() + 0, keys.mk.begin() + 16, keys.k_encr.begin());
    std::copy(keys.mk.begin() + 16, keys.mk.begin() + 48, keys.k_aut.begin());
    std::copy(keys.mk.begin() + 48, keys.mk.begin() + 80, keys.k_re.begin());
    std::copy(keys.mk.begin() + 80, keys.mk.begin() + 144, keys.msk.begin());
    std::copy(keys.mk.begin() + 144, keys.mk.begin() + 208, keys.emsk.begin());
    return Status::success();
}

Status compute_frame_mac(const HmacSha256Fn& hmac, ByteView k_aut,
                         ByteView frame, FixedBytes<16>& mac) {
    if (!hmac) {
        return Status::failure(Error::CallbackFailed, "HMAC-SHA-256 callback is not installed");
    }
    if (k_aut.size != 32) {
        return Status::failure(Error::InvalidArgument, "K_aut must be 32 bytes for HMAC-SHA-256");
    }

    Bytes mac_input(frame.data, frame.data + frame.size);
    Status zero_status = zero_mac_value(mac_input);
    if (!zero_status.ok()) {
        return zero_status;
    }

    FixedBytes<32> digest{};
    Status status = hmac_sha256(hmac, k_aut, ByteView{mac_input}, digest);
    if (!status.ok()) {
        return status;
    }
    std::copy(digest.begin(), digest.begin() + kMacLength, mac.begin());
    return Status::success();
}

Status verify_frame_mac(const HmacSha256Fn& hmac, ByteView k_aut,
                        ByteView frame, ByteView received_mac, bool& valid) {
    valid = false;
    if (received_mac.size != kMacLength) {
        return Status::failure(Error::InvalidArgument, "received AT_MAC must be 16 bytes");
    }
    FixedBytes<16> expected{};
    Status status = compute_frame_mac(hmac, k_aut, frame, expected);
    if (!status.ok()) {
        return status;
    }
    valid = constant_time_equal(expected.data(), received_mac.data, kMacLength);
    return Status::success();
}

Status seal_frame_mac(Bytes& frame, ByteView k_aut, const HmacSha256Fn& hmac) {
    FixedBytes<16> mac{};
    Status status = compute_frame_mac(hmac, k_aut, ByteView{frame}, mac);
    if (!status.ok()) {
        return status;
    }
    return patch_mac(frame, ByteView{mac});
}

}  // namespace eapaka

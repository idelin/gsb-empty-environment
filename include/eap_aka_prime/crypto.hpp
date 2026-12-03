#pragma once

#include "eap_aka_prime/common.hpp"

#include <functional>

namespace eapaka {

using HmacSha256Fn =
    std::function<bool(ByteView key, ByteView message, FixedBytes<32>& digest)>;

struct ChallengeVector {
    FixedBytes<6> ak{};
    FixedBytes<16> ck{};
    FixedBytes<16> ik{};
    Bytes res;
    FixedBytes<8> mac_a{};
};

struct MilenageChallengeRequest {
    ByteView identity;
    FixedBytes<16> rand{};
    std::uint64_t sqn48 = 0;
    std::uint16_t amf = 0x8000;
};

using MilenageChallengeFn =
    std::function<Status(const MilenageChallengeRequest& request, ChallengeVector& vector)>;

using MilenageAkFn = std::function<Status(const FixedBytes<16>& rand, FixedBytes<6>& ak)>;

struct AutsRecovery {
    bool mac_valid = false;
    FixedBytes<6> sqn_ms{};
};

using MilenageResyncFn =
    std::function<Status(ByteView rand, ByteView auts14, AutsRecovery& recovery)>;

using MilenageAutsGeneratorFn =
    std::function<Status(const FixedBytes<16>& rand, std::uint64_t local_sqn48,
                        FixedBytes<14>& auts)>;

struct KeyMaterial {
    std::uint16_t kdf = 1;
    FixedBytes<16> ck_prime{};
    FixedBytes<16> ik_prime{};
    Bytes mk;
    FixedBytes<16> k_encr{};
    FixedBytes<32> k_aut{};
    FixedBytes<32> k_re{};
    FixedBytes<64> msk{};
    FixedBytes<64> emsk{};
};

struct DeriveKeysRequest {
    FixedBytes<16> ck{};
    FixedBytes<16> ik{};
    ByteView network_name;
    ByteView sqn_xor_ak;
    ByteView identity;
    std::uint16_t kdf = 1;
};

Status hmac_sha256(const HmacSha256Fn& hmac, ByteView key, ByteView message,
                  FixedBytes<32>& digest);

Status derive_aka_prime_keys(const HmacSha256Fn& hmac,
                             const DeriveKeysRequest& request, KeyMaterial& keys);

Status compute_frame_mac(const HmacSha256Fn& hmac, ByteView k_aut,
                         ByteView frame, FixedBytes<16>& mac);

Status verify_frame_mac(const HmacSha256Fn& hmac, ByteView k_aut,
                        ByteView frame, ByteView received_mac, bool& valid);

Status seal_frame_mac(Bytes& frame, ByteView k_aut, const HmacSha256Fn& hmac);

}  // namespace eapaka

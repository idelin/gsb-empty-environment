#include "eap_aka_prime/challenge_guard.hpp"

#include <cstring>

namespace eapaka {

ChallengeGuard::ChallengeGuard(ChallengeGuardOptions options, HmacSha256Fn hmac,
                               MilenageAkFn derive_ak, MilenageChallengeFn milenage,
                               MilenageAutsGeneratorFn generate_auts)
    : options_(std::move(options)),
      hmac_(std::move(hmac)),
      derive_ak_(std::move(derive_ak)),
      milenage_(std::move(milenage)),
      generate_auts_(std::move(generate_auts)),
      window_(options_.sqn_index_bits, options_.sqn_delta),
      budget_(options_.max_sync_failures) {}

Status ChallengeGuard::inspect(ByteView wire, ChallengeVerdict& verdict) {
    verdict = ChallengeVerdict{};

    Status decode_status = decode_frame(wire, verdict.frame);
    if (!decode_status.ok()) {
        verdict.status = decode_status;
        return decode_status;
    }
    if (verdict.frame.subtype != static_cast<Byte>(AkaSubtype::Challenge)) {
        Status status = Status::failure(Error::UnsupportedSubtype,
                                        "ChallengeGuard only inspects AKA'-Challenge frames");
        verdict.status = status;
        return status;
    }

    Status binding_status = validate_challenge_binding(verdict.frame, options_.kdf,
                                                       verdict.network_name, verdict.kdf);
    if (!binding_status.ok()) {
        verdict.status = binding_status;
        return binding_status;
    }

    const Attribute* rand_attribute = verdict.frame.rand();
    const Attribute* autn_attribute = verdict.frame.autn();
    if (rand_attribute == nullptr || autn_attribute == nullptr) {
        Status status = Status::failure(Error::MissingAttribute,
                                        "AT_RAND and AT_AUTN are required");
        verdict.status = status;
        return status;
    }

    FixedBytes<16> rand{};
    std::copy(rand_attribute->value.begin(), rand_attribute->value.begin() + kRandLength,
              rand.begin());
    const Byte* autn = autn_attribute->value.data();
    const std::uint16_t amf = load_be16(autn + 6);
    verdict.amf_separation_bit_set = (amf & 0x8000U) != 0;
    if (!verdict.amf_separation_bit_set) {
        Status status = Status::failure(Error::AmfSeparationBitClear,
                                         "AMF separation bit is zero; EAP-AKA' refuses legacy AKA");
        verdict.status = status;
        return status;
    }

    if (!derive_ak_) {
        Status status = Status::failure(Error::CallbackFailed, "Milenage AK callback is missing");
        verdict.status = status;
        return status;
    }
    Status ak_status = derive_ak_(rand, verdict.aka.ak);
    if (!ak_status.ok()) {
        verdict.status = ak_status;
        return ak_status;
    }

    FixedBytes<6> sqn_xor_ak{};
    FixedBytes<6> sqn_bytes{};
    std::copy(autn, autn + 6, sqn_xor_ak.begin());
    for (std::size_t i = 0; i < 6; ++i) {
        sqn_bytes[i] = static_cast<Byte>(sqn_xor_ak[i] ^ verdict.aka.ak[i]);
    }
    verdict.sqn = parse_sqn_bytes(ByteView{sqn_bytes}, options_.sqn_index_bits);

    MilenageChallengeRequest milenage_request;
    const Bytes identity_bytes = as_bytes(options_.identity);
    milenage_request.identity = ByteView{identity_bytes};
    milenage_request.rand = rand;
    milenage_request.sqn48 = verdict.sqn.sqn48;
    milenage_request.amf = amf;
    Status milenage_status = milenage_(milenage_request, verdict.aka);
    if (!milenage_status.ok()) {
        verdict.status = milenage_status;
        return milenage_status;
    }

    if (options_.verify_autn_mac) {
        verdict.autn_mac_valid =
            constant_time_equal(verdict.aka.mac_a.data(), autn + 8, 8);
        if (!verdict.autn_mac_valid) {
            Status status = Status::failure(Error::MacMismatch, "AT_AUTN MAC-A verification failed");
            verdict.status = status;
            return status;
        }
    }

    Status window_status = window_.check(verdict.sqn);
    if (!window_status.ok()) {
        if (!budget_.consume()) {
            Status limit_status = Status::failure(
                Error::ResyncLimitExceeded, "per-session synchronization retry hard limit reached");
            verdict.status = limit_status;
            return limit_status;
        }
        verdict.sync_failures_sent = budget_.used();

        if (generate_auts_) {
            const std::uint64_t local_seq = window_.last_seq(verdict.sqn.ind);
            const std::uint64_t local_sqn =
                compose_sqn(local_seq, verdict.sqn.ind, options_.sqn_index_bits);
            FixedBytes<14> auts{};
            Status auts_status = generate_auts_(rand, local_sqn, auts);
            if (auts_status.ok()) {
                verdict.sync_failure =
                    build_sync_failure_frame(verdict.frame.identifier, ByteView{auts});
            }
        }
        verdict.status = window_status;
        return window_status;
    }
    window_.advance(verdict.sqn);

    DeriveKeysRequest key_request;
    key_request.ck = verdict.aka.ck;
    key_request.ik = verdict.aka.ik;
    key_request.network_name = ByteView{verdict.network_name};
    key_request.sqn_xor_ak = ByteView{sqn_xor_ak};
    key_request.identity = ByteView{identity_bytes};
    key_request.kdf = verdict.kdf.selected;
    Status key_status = derive_aka_prime_keys(hmac_, key_request, verdict.keys);
    if (!key_status.ok()) {
        verdict.status = key_status;
        return key_status;
    }

    const Attribute* mac_attribute = verdict.frame.mac();
    if (mac_attribute == nullptr) {
        Status status = Status::failure(Error::MissingAttribute, "AT_MAC is required");
        verdict.status = status;
        return status;
    }
    ByteView received_mac(mac_attribute->value.data(), kMacLength);
    Status mac_status = verify_frame_mac(hmac_, ByteView{verdict.keys.k_aut},
                                         ByteView{verdict.frame.wire}, received_mac,
                                         verdict.at_mac_valid);
    if (!mac_status.ok()) {
        verdict.status = mac_status;
        return mac_status;
    }
    if (options_.verify_at_mac && !verdict.at_mac_valid) {
        Status status = Status::failure(Error::MacMismatch, "AT_MAC verification failed");
        verdict.status = status;
        return status;
    }

    verdict.status = Status::success();
    return Status::success();
}

}  // namespace eapaka

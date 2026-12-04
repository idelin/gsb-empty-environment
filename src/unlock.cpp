#include "bitlocker/bitlocker.hpp"

#include "internal.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <string>
#include <vector>

namespace bitlocker {

namespace {

using NonceSet = std::set<std::array<std::uint8_t, kNonceSize>>;

void collectByValueType(const Datum& root,
                        ValueType value_type,
                        std::vector<const Datum*>& matches,
                        bool include_root) {
    if (include_root &&
        root.value_type == static_cast<std::uint16_t>(value_type)) {
        matches.push_back(&root);
    }
    for (const Datum& child : root.children) {
        collectByValueType(child, value_type, matches, true);
    }
}

bool supportedWrappedKeyLength(std::size_t length) {
    return length == 16U || length == 24U || length == 32U;
}

Status checkAlgorithmPolicy(const UnlockRequest& request,
                           std::uint32_t algorithm,
                           std::string* error) {
    if (algorithm == static_cast<std::uint32_t>(FvekAlgorithm::ClearKey)) {
        return detail::fail(Status::ClearKeyRejected, error,
                            "Clear Key FVEK algorithm is forbidden");
    }

    std::vector<std::uint32_t> allowed = request.allowed_fvek_algorithms;
    if (allowed.empty()) {
        allowed = {
            static_cast<std::uint32_t>(FvekAlgorithm::Aes128Ccm),
            static_cast<std::uint32_t>(FvekAlgorithm::Aes256Ccm),
            static_cast<std::uint32_t>(FvekAlgorithm::Aes128Xts),
            static_cast<std::uint32_t>(FvekAlgorithm::Aes256Xts),
        };
    }

    if (std::find(allowed.begin(), allowed.end(), algorithm) == allowed.end()) {
        switch (static_cast<FvekAlgorithm>(algorithm)) {
            case FvekAlgorithm::Aes128Ccm:
            case FvekAlgorithm::Aes256Ccm:
            case FvekAlgorithm::Aes128Xts:
            case FvekAlgorithm::Aes256Xts:
                return detail::fail(Status::AlgorithmDowngrade, error,
                                    "FVEK algorithm is not in the allowed policy set");
            case FvekAlgorithm::ClearKey:
                return detail::fail(Status::ClearKeyRejected, error,
                                    "Clear Key FVEK algorithm is forbidden");
            default:
                return detail::fail(Status::UnknownAlgorithm, error,
                                    "unknown FVEK algorithm identifier");
        }
    }

    return Status::Ok;
}

Status openCcmEnvelope(const CryptoHost& crypto,
                       const Datum& envelope_datum,
                       const std::vector<std::uint8_t>& kek,
                       NonceSet& seen_nonces,
                       std::vector<std::uint8_t>& plaintext,
                       std::string* error) {
    if (!crypto.aes_ccm_decrypt) {
        return detail::fail(Status::CryptoCallbackMissing, error,
                            "AES-CCM host callback is not installed");
    }

    const std::vector<std::uint8_t>& value = envelope_datum.value;
    if (value.size() < kNonceSize + kMacSize + 16U) {
        return detail::fail(Status::MalformedDatumValue, error,
                            "AES-CCM envelope is too short for nonce, key and MAC");
    }

    const std::size_t ciphertext_length =
        value.size() - kNonceSize - kMacSize;
    if (!supportedWrappedKeyLength(ciphertext_length)) {
        return detail::fail(Status::InvalidWrappedKeyLength, error,
                            "wrapped key length is not 16, 24 or 32 bytes");
    }

    std::array<std::uint8_t, kNonceSize> nonce{};
    std::copy(value.begin(), value.begin() + kNonceSize, nonce.begin());
    if (!seen_nonces.insert(nonce).second) {
        return detail::fail(Status::NonceReuse, error,
                            "AES-CCM nonce was reused across key envelopes");
    }

    const std::uint8_t* nonce_pointer = value.data();
    const std::uint8_t* ciphertext_pointer = value.data() + kNonceSize;
    const std::uint8_t* mac_pointer =
        value.data() + kNonceSize + ciphertext_length;

    CcmRequest request;
    request.key = kek.data();
    request.key_size = kek.size();
    request.nonce = nonce_pointer;
    request.nonce_size = kNonceSize;
    request.aad = nullptr;
    request.aad_size = 0;
    request.ciphertext = ciphertext_pointer;
    request.ciphertext_size = ciphertext_length;
    request.mac = mac_pointer;
    request.mac_size = kMacSize;

    CcmOutput output;
    if (!crypto.aes_ccm_decrypt(request, output) || !output.operation_succeeded) {
        return detail::fail(Status::CryptoOperationFailed, error,
                            "host AES-CCM decryption operation failed");
    }
    if (output.plaintext.size() != ciphertext_length) {
        return detail::fail(Status::CryptoOperationFailed, error,
                            "AES-CCM callback returned an unexpected plaintext length");
    }
    if (output.computed_mac.size() != kMacSize) {
        return detail::fail(Status::CryptoOperationFailed, error,
                            "AES-CCM callback returned an invalid MAC length");
    }

    if (!constantTimeEqual(mac_pointer, output.computed_mac.data(), kMacSize)) {
        return detail::fail(Status::AuthenticationFailed, error,
                            "AES-CCM tag verification failed");
    }

    plaintext = std::move(output.plaintext);
    return Status::Ok;
}

const Datum* findMatchingVmK(const DatumTree& tree,
                             const std::array<std::uint8_t, kProtectionIdSize>& id,
                             std::string* error) {
    const Datum* match = nullptr;
    std::size_t match_count = 0;

    for (const Datum& datum : tree.entries) {
        if (datum.entry_type != static_cast<std::uint16_t>(EntryType::Vmk) ||
            datum.value_type != static_cast<std::uint16_t>(ValueType::Vmk)) {
            continue;
        }
        if (datum.value.size() < kProtectionIdSize) {
            continue;
        }
        std::array<std::uint8_t, kProtectionIdSize> candidate_id{};
        std::copy(datum.value.begin(), datum.value.begin() + kProtectionIdSize,
                  candidate_id.begin());
        if (candidate_id == id) {
            match = &datum;
            ++match_count;
        }
    }

    if (match_count == 0) {
        detail::fail(Status::ProtectionNotFound, error,
                     "no VMK protector matches the 16-byte ProtectionID");
        return nullptr;
    }
    if (match_count > 1) {
        detail::fail(Status::MultipleProtectors, error,
                     "multiple VMK protectors share the requested ProtectionID");
        return nullptr;
    }
    return match;
}

Status parseStretchParameters(const Datum& stretch_datum,
                             std::array<std::uint8_t, 16>& salt,
                             std::uint32_t& iterations,
                             std::string* error) {
    if (stretch_datum.value.size() != 16U + sizeof(std::uint32_t)) {
        return detail::fail(Status::MalformedDatumValue, error,
                            "STRETCH_KEY must contain a 16-byte salt and uint32 iteration count");
    }
    std::copy(stretch_datum.value.begin(), stretch_datum.value.begin() + 16,
              salt.begin());
    iterations = detail::readLe32(stretch_datum.value.data() + 16);
    return Status::Ok;
}

}  // namespace

Status BitlockerMetadata::unlock(ByteView media,
                                const UnlockRequest& request,
                                WatermarkStore* watermark,
                                UnlockResult& result,
                                std::string* error) const {
    result = UnlockResult{};

    ConsensusResult consensus;
    Status status = resolveConsensus(media, watermark, consensus, error);
    if (status != Status::Ok) {
        return status;
    }

    status = checkAlgorithmPolicy(request, consensus.metadata.fvek_algorithm, error);
    if (status != Status::Ok) {
        return status;
    }

    if (!crypto_.aes_ccm_decrypt) {
        return detail::fail(Status::CryptoCallbackMissing, error,
                            "AES-CCM host callback is required for key unwrapping");
    }

    const Datum* vmk_container =
        findMatchingVmK(consensus.tree, request.protection_id, error);
    if (vmk_container == nullptr) {
        return Status::ProtectionNotFound;
    }

    std::vector<const Datum*> stretch_datums;
    collectByValueType(*vmk_container, ValueType::StretchKey, stretch_datums, true);
    if (stretch_datums.empty()) {
        return detail::fail(Status::MissingStretchKey, error,
                            "selected VMK protector has no STRETCH_KEY");
    }
    if (stretch_datums.size() > 1) {
        return detail::fail(Status::MultipleProtectors, error,
                            "selected VMK protector contains multiple STRETCH_KEY values");
    }

    std::array<std::uint8_t, 16> salt{};
    std::uint32_t stretch_iterations = 0;
    status = parseStretchParameters(*stretch_datums.front(), salt,
                                     stretch_iterations, error);
    if (status != Status::Ok) {
        return status;
    }

    std::array<std::uint8_t, kSha256Size> kek{};
    status = deriveStretchKek(
        ByteView(request.secret.data(), request.secret.size()),
        ByteView(salt.data(), salt.size()),
        stretch_iterations,
        request.min_stretch_iterations,
        crypto_.sha256,
        kek);
    if (status != Status::Ok) {
        if (error != nullptr) {
            *error = status == Status::WeakStretchIterations
                          ? "STRETCH_KEY iteration count is below the configured minimum"
                          : "KEK derivation failed";
        }
        return status;
    }

    std::vector<const Datum*> vmk_envelopes;
    collectByValueType(*vmk_container, ValueType::AesCcmEnc, vmk_envelopes, true);
    if (vmk_envelopes.empty()) {
        std::vector<const Datum*> raw_keys;
        collectByValueType(*vmk_container, ValueType::Key, raw_keys, true);
        if (!raw_keys.empty()) {
            return detail::fail(Status::ClearKeyRejected, error,
                                "VMK protector contains an unencrypted KEY value");
        }
        return detail::fail(Status::MalformedDatumValue, error,
                            "selected VMK protector has no AES-CCM encrypted VMK");
    }
    if (vmk_envelopes.size() > 1) {
        return detail::fail(Status::MultipleProtectors, error,
                            "selected VMK protector contains multiple VMK envelopes");
    }

    NonceSet seen_nonces;
    std::vector<std::uint8_t> vmk;
    status = openCcmEnvelope(crypto_, *vmk_envelopes.front(),
                            std::vector<std::uint8_t>(kek.begin(), kek.end()),
                            seen_nonces, vmk, error);
    if (status != Status::Ok) {
        return status;
    }

    std::vector<const Datum*> fvek_envelopes;
    std::vector<const Datum*> raw_fveks;
    for (const Datum& datum : consensus.tree.entries) {
        if (datum.entry_type != static_cast<std::uint16_t>(EntryType::Fvek)) {
            continue;
        }
        if (datum.value_type == static_cast<std::uint16_t>(ValueType::AesCcmEnc)) {
            fvek_envelopes.push_back(&datum);
        } else if (datum.value_type == static_cast<std::uint16_t>(ValueType::Key)) {
            raw_fveks.push_back(&datum);
        }
    }

    if (fvek_envelopes.empty()) {
        if (!raw_fveks.empty()) {
            return detail::fail(Status::ClearKeyRejected, error,
                                "FVEK is stored as an unencrypted KEY");
        }
        return detail::fail(Status::MalformedDatumValue, error,
                            "metadata contains no AES-CCM encrypted FVEK");
    }
    if (fvek_envelopes.size() > 1) {
        return detail::fail(Status::MultipleProtectors, error,
                            "metadata contains multiple FVEK envelopes");
    }

    std::vector<std::uint8_t> fvek;
    status = openCcmEnvelope(crypto_, *fvek_envelopes.front(), vmk,
                            seen_nonces, fvek, error);
    if (status != Status::Ok) {
        return status;
    }

    if (consensus.metadata.fvek_algorithm ==
            static_cast<std::uint32_t>(FvekAlgorithm::Aes128Ccm) ||
        consensus.metadata.fvek_algorithm ==
            static_cast<std::uint32_t>(FvekAlgorithm::Aes128Xts)) {
        if (fvek.size() != 16U) {
            return detail::fail(Status::AlgorithmDowngrade, error,
                                "128-bit FVEK algorithm is paired with a 256-bit key");
        }
    } else if (consensus.metadata.fvek_algorithm ==
                   static_cast<std::uint32_t>(FvekAlgorithm::Aes256Ccm) ||
               consensus.metadata.fvek_algorithm ==
                   static_cast<std::uint32_t>(FvekAlgorithm::Aes256Xts)) {
        if (fvek.size() != 32U) {
            return detail::fail(Status::AlgorithmDowngrade, error,
                                "256-bit FVEK algorithm is paired with an unexpected key length");
        }
    }

    if (watermark != nullptr && !watermark->storeGeneration(consensus.generation)) {
        return detail::fail(Status::WatermarkError, error,
                            "persistent generation watermark could not be updated");
    }

    result.volume_master_key = std::move(vmk);
    result.full_volume_encryption_key = std::move(fvek);
    result.protection_id = request.protection_id;
    result.generation = consensus.generation;
    result.selected_copy = consensus.selected_index;
    result.stretch_iterations = stretch_iterations;
    return Status::Ok;
}

}  // namespace bitlocker

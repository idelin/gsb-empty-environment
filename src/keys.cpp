#include "ft_wlc/keys.hpp"

#include <cstring>

namespace ft_wlc {

namespace {

ByteView labelView(const char* label) {
    return ByteView(reinterpret_cast<const Byte*>(label), std::strlen(label));
}

void appendBytes(Bytes& output, ByteView input) {
    output.insert(output.end(), input.begin(), input.end());
}

Status validateDomainBinding(const FtDomainBinding& binding) {
    if (!binding.rootKey.empty()) {
        // Root key length is policy-specific; the callback KDF accepts any
        // non-empty key material.
    } else {
        return failStatus(ErrorCode::InvalidArgument, "FT root key is empty");
    }
    if (binding.mdid.size() != kMdIdLength) {
        return failStatus(ErrorCode::InvalidMdie, "MDID binding must contain exactly two bytes");
    }
    if (binding.r0khId.empty() || binding.r0khId.size() > 48) {
        return failStatus(ErrorCode::InvalidSubelement, "R0KH-ID binding has invalid length");
    }
    if (binding.r1khId.empty() || binding.r1khId.size() > 48) {
        return failStatus(ErrorCode::InvalidSubelement, "R1KH-ID binding has invalid length");
    }
    if (binding.ssid.size() > 0xffU) {
        return failStatus(ErrorCode::InvalidArgument, "SSID is longer than one-byte length field");
    }
    return okStatus();
}

}  // namespace

FtKeyEngine::FtKeyEngine(HmacSha256Callback hmac) : hmac_(std::move(hmac)) {}

Status FtKeyEngine::deriveRootHierarchy(const FtDomainBinding& binding, FtKeySet& keys) const {
    if (!hmac_) return failStatus(ErrorCode::KeyDerivationFailed, "HMAC-SHA256 callback is not installed");
    Status status = validateDomainBinding(binding);
    if (!status) return status;

    Bytes r0Context;
    r0Context.reserve(1 + binding.ssid.size() + kMdIdLength + 1 +
                      binding.r0khId.size() + 6);
    r0Context.push_back(static_cast<Byte>(binding.ssid.size()));
    appendBytes(r0Context, ByteView(binding.ssid));
    appendBytes(r0Context, ByteView(binding.mdid));
    r0Context.push_back(static_cast<Byte>(binding.r0khId.size()));
    appendBytes(r0Context, ByteView(binding.r0khId));
    appendBytes(r0Context, ByteView(binding.staMac.octets));

    status = kdfHashLength(hmac_, ByteView(binding.rootKey), labelView("FT-R0"),
                           ByteView(r0Context), kPmkNameLength * 2, keys.pmkR0);
    if (!status) return status;

    Bytes r0NameContext = concatBytes({
        ByteView(binding.mdid),
        ByteView(binding.r0khId),
        ByteView(binding.staMac.octets)
    });
    status = kdfHashLength(hmac_, ByteView(keys.pmkR0), labelView("FT-R0N"),
                           ByteView(r0NameContext), kPmkNameLength, keys.pmkr0Name);
    if (!status) return status;

    Bytes r1Context = concatBytes({
        ByteView(binding.r1khId),
        ByteView(binding.staMac.octets)
    });
    status = kdfHashLength(hmac_, ByteView(keys.pmkR0), labelView("FT-R1"),
                           ByteView(r1Context), 32, keys.pmkR1);
    if (!status) return status;

    Bytes r1NameContext = concatBytes({
        ByteView(keys.pmkr0Name),
        ByteView(binding.r1khId),
        ByteView(binding.staMac.octets),
        ByteView(binding.apMac.octets)
    });
    status = kdfHashLength(hmac_, ByteView(keys.pmkR1), labelView("FT-R1N"),
                           ByteView(r1NameContext), kPmkNameLength, keys.pmkr1Name);
    if (!status) return status;

    return okStatus();
}

Status FtKeyEngine::derivePtk(const FtDomainBinding& binding, FtKeySet& keys) const {
    if (!hmac_) return failStatus(ErrorCode::KeyDerivationFailed, "HMAC-SHA256 callback is not installed");
    if (keys.pmkR1.size() != 32) {
        return failStatus(ErrorCode::KeyDerivationFailed, "PMK-R1 is not a 32-byte key");
    }
    if (binding.snonce.size() != kNonceLength || binding.anonce.size() != kNonceLength) {
        return failStatus(ErrorCode::InvalidArgument, "FT nonces must each be 32 bytes");
    }
    if (binding.ptkLength < 48 || binding.ptkLength > 128) {
        return failStatus(ErrorCode::InvalidArgument, "FT PTK length must be between 48 and 128 bytes");
    }

    Bytes ptkContext = concatBytes({
        ByteView(binding.snonce),
        ByteView(binding.anonce),
        ByteView(binding.apMac.octets),
        ByteView(binding.staMac.octets)
    });
    Status status = kdfHashLength(hmac_, ByteView(keys.pmkR1), labelView("FT-PTK"),
                                  ByteView(ptkContext), binding.ptkLength, keys.ptk);
    if (!status) return status;

    keys.kck.assign(keys.ptk.begin(), keys.ptk.begin() + 16);
    keys.kek.assign(keys.ptk.begin() + 16, keys.ptk.begin() + 32);
    keys.tk.assign(keys.ptk.begin() + 32, keys.ptk.end());
    return okStatus();
}

Status FtKeyEngine::deriveAll(const FtDomainBinding& binding, FtKeySet& keys) const {
    Status status = deriveRootHierarchy(binding, keys);
    if (!status) return status;
    return derivePtk(binding, keys);
}

}  // namespace ft_wlc

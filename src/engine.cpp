#include "bacnet/clause24/engine.hpp"

#include <cstring>
#include <cstdlib>
#include <limits>
#include <utility>

#include "bacnet/clause24/aes128.hpp"
#include "bacnet/clause24/hmac.hpp"

namespace bacnet::clause24 {

const char* errorName(Error error) {
    switch (error) {
    case Error::Ok: return "Ok";
    case Error::MalformedFrame: return "MalformedFrame";
    case Error::Truncated: return "Truncated";
    case Error::BadAddressLength: return "BadAddressLength";
    case Error::SignatureMissing: return "SignatureMissing";
    case Error::SignatureMalformed: return "SignatureMalformed";
    case Error::AuthenticationRequired: return "AuthenticationRequired";
    case Error::EncryptedWithoutAuthentication: return "EncryptedWithoutAuthentication";
    case Error::IllegalControlCombination: return "IllegalControlCombination";
    case Error::UnknownKey: return "UnknownKey";
    case Error::KeyRevisionRevoked: return "KeyRevisionRevoked";
    case Error::KeyDowngrade: return "KeyDowngrade";
    case Error::KeyRevisionExists: return "KeyRevisionExists";
    case Error::AuthenticationFailed: return "AuthenticationFailed";
    case Error::PaddingInvalid: return "PaddingInvalid";
    case Error::DecryptFailed: return "DecryptFailed";
    case Error::TimestampOutOfWindow: return "TimestampOutOfWindow";
    case Error::MessageIdZero: return "MessageIdZero";
    case Error::MessageIdDuplicate: return "MessageIdDuplicate";
    case Error::MessageIdTooOld: return "MessageIdTooOld";
    case Error::MessageIdExhausted: return "MessageIdExhausted";
    case Error::MessageIdWrapBlocked: return "MessageIdWrapBlocked";
    case Error::InvalidArgument: return "InvalidArgument";
    case Error::Unsupported: return "Unsupported";
    }
    return "Unknown";
}

SecurityEngine::SecurityEngine(KeyRing& ring, ClockFn clock, EngineConfig config)
    : ring_(ring), clock_(std::move(clock)), config_(config) {
    if (!clock_) clock_ = systemClockSeconds;
}

Result<Bytes> SecurityEngine::seal(const SealRequest& request) {
    const std::uint32_t timestamp =
        request.timestamp != 0 ? request.timestamp : clock_();

    // Sending always uses the active (newest) generation.  Sealing with a
    // legacy revision is refused as a downgrade so a stale stack cannot keep
    // emitting traffic under a retiring key.
    KeyLookup keyLookup = ring_.find(request.keyRevision, request.keyIdentifier);
    if (keyLookup.status == KeyLookupStatus::Revoked) {
        return Error::KeyRevisionRevoked;
    }
    if (keyLookup.status == KeyLookupStatus::NotFound || keyLookup.key == nullptr) {
        return Error::UnknownKey;
    }
    if (keyLookup.legacy()) {
        return Error::KeyDowngrade;
    }
    const KeySet& key = *keyLookup.key;

    std::uint32_t messageId = request.messageId;
    if (messageId == 0) {
        Result<std::uint32_t> allocated =
            allocator_.allocate(ReplayKey{request.sourceDeviceInstance,
                                          request.keyRevision});
        if (!allocated.ok()) return allocated.error();
        messageId = allocated.value();
    }
    if (messageId == 0) return Error::MessageIdZero;

    Control control = Control::make(
        request.encrypt, request.authenticate, request.doNotUnwrap,
        request.doNotDecrypt, request.destination.present(), request.source.present());
    Status controlStatus = validateControl(control);
    if (!controlStatus.ok()) return controlStatus.error();

    WrapperHeader header;
    header.control = control;
    header.keyRevision = request.keyRevision;
    header.keyIdentifier = request.keyIdentifier;
    header.sourceDeviceInstance = request.sourceDeviceInstance;
    header.messageId = messageId;
    header.timestamp = timestamp;
    header.destination = request.destination;
    header.source = request.source;

    Bytes body;
    if (request.encrypt) {
        const std::array<Byte, kAesBlockSize> iv = deriveWrapperIv(
            key.aesKey, header.keyRevision, header.keyIdentifier,
            header.sourceDeviceInstance, header.messageId, header.timestamp);
        Result<Bytes> ciphertext =
            aes128CbcEncrypt(key.aesKey, iv, ByteView(request.payload));
        if (!ciphertext.ok()) return ciphertext.error();
        body = ciphertext.take();
    } else {
        body = request.payload;
    }

    const std::array<Byte, 32>* hmacKey =
        request.authenticate ? &key.hmacKey : nullptr;
    Result<Bytes> frame = encodeWrapper(header, ByteView(body), hmacKey);
    if (!frame.ok()) return frame.error();
    return frame.take();
}

Result<OpenResult> SecurityEngine::open(ByteView frame) {
    Result<ParsedWrapper> parsedResult = parseWrapper(frame);
    if (!parsedResult.ok()) return parsedResult.error();
    ParsedWrapper parsed = parsedResult.take();
    const WrapperHeader& header = parsed.header;

    Status controlStatus = validateControl(header.control);
    if (!controlStatus.ok()) return controlStatus.error();

    if (config_.requireAuthentication && !header.control.authenticationIncluded) {
        return Error::AuthenticationRequired;
    }

    KeyLookup keyLookup = ring_.find(header.keyRevision, header.keyIdentifier);
    if (keyLookup.status == KeyLookupStatus::Revoked) {
        return Error::KeyRevisionRevoked;
    }
    if (keyLookup.status == KeyLookupStatus::NotFound || keyLookup.key == nullptr) {
        return Error::UnknownKey;
    }
    const KeySet& key = *keyLookup.key;

    // 1) Verify integrity first (encrypt-then-MAC), over Control through the
    //    end of the ciphertext/plaintext body, with a constant-time compare.
    bool authenticated = false;
    if (header.control.authenticationIncluded) {
        if (parsed.signature.size() != kSignatureLength) {
            return Error::SignatureMalformed;
        }
        std::array<Byte, kSignatureLength> signature{};
        std::memcpy(signature.data(), parsed.signature.data(), kSignatureLength);
        ByteView covered(frame.data(), parsed.macCoveredLength);
        if (!verifyWrapperSignature(covered, signature, key.hmacKey)) {
            return Error::AuthenticationFailed;
        }
        authenticated = true;
    }

    // 2) Confidentiality.  Block alignment is enforced before any padding
    //    logic so malformed ciphertext is rejected uniformly.
    Bytes plaintext;
    bool decrypted = false;
    if (header.control.payloadEncrypted) {
        if (parsed.body.empty() || (parsed.body.size() % kAesBlockSize) != 0) {
            return Error::PaddingInvalid;
        }
        if (header.control.doNotDecrypt) {
            // Router/forwarding path: authenticate (done above) but leave the
            // ciphertext untouched for the next security domain.
            plaintext = parsed.body;
        } else {
            const std::array<Byte, kAesBlockSize> iv = deriveWrapperIv(
                key.aesKey, header.keyRevision, header.keyIdentifier,
                header.sourceDeviceInstance, header.messageId, header.timestamp);
            Result<Bytes> decryptedResult =
                aes128CbcDecrypt(key.aesKey, iv, ByteView(parsed.body));
            if (!decryptedResult.ok()) return decryptedResult.error();
            plaintext = decryptedResult.take();
            decrypted = true;
        }
    } else {
        plaintext = parsed.body;
    }

    // 3) Bidirectional clock drift window.
    if (config_.enforceTimestamp) {
        const std::uint32_t now = clock_();
        const std::int64_t delta =
            static_cast<std::int64_t>(header.timestamp) - static_cast<std::int64_t>(now);
        const std::int64_t skew = static_cast<std::int64_t>(config_.clockSkewSeconds);
        if (delta < -skew || delta > skew) {
            return Error::TimestampOutOfWindow;
        }
    }

    // 4) Device/key-revision scoped 64-bit sliding replay window.
    if (config_.enforceReplay) {
        Error replayError = replay_.check(
            ReplayKey{header.sourceDeviceInstance, header.keyRevision},
            header.messageId);
        if (replayError != Error::Ok) return replayError;
    }

    OpenResult result;
    result.header = header;
    result.payload = std::move(plaintext);
    result.encrypted = header.control.payloadEncrypted;
    result.decrypted = decrypted;
    result.authenticated = authenticated;
    result.usedLegacyKey = keyLookup.legacy();
    return Result<OpenResult>(std::move(result));
}

} // namespace bacnet::clause24

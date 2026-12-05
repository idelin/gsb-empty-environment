#include "wmbus/engine.hpp"

#include "wmbus/oms.hpp"

#include <utility>

namespace wmbus {

namespace {

FragmentIdentity makeFragmentIdentity(const DeviceAddress& address,
                                      std::uint8_t keyId,
                                      std::uint8_t keyVersion) {
    FragmentIdentity identity;
    identity.m = address.m;
    identity.a = address.a;
    identity.keyId = keyId;
    identity.keyVersion = keyVersion;
    return identity;
}

} // namespace

WmbusEngine::WmbusEngine() : reassembler_(ReassemblyLimits{}) {}

WmbusEngine::WmbusEngine(ReassemblyLimits reassemblyLimits)
    : reassembler_(reassemblyLimits) {}

WmbusEngine::DeviceContext* WmbusEngine::findDevice(
    const DeviceAddress& address) {
    auto it = devices_.find(deviceKeyString(address));
    if (it == devices_.end()) {
        return nullptr;
    }
    return it->second.get();
}

const WmbusEngine::DeviceContext* WmbusEngine::findDevice(
    const DeviceAddress& address) const {
    auto it = devices_.find(deviceKeyString(address));
    if (it == devices_.end()) {
        return nullptr;
    }
    return it->second.get();
}

WmbusEngine::KeyRecord* WmbusEngine::resolveKey(DeviceContext& context,
                                                std::uint8_t keyId,
                                                std::uint8_t keyVersion) {
    if (keyId == 0 && keyVersion == 0) {
        if (!context.hasCurrentKey) {
            return nullptr;
        }
        keyId = context.currentKeyId;
        keyVersion = context.currentKeyVersion;
    }
    for (KeyRecord& record : context.keys) {
        if (record.id == keyId && record.version == keyVersion) {
            return &record;
        }
    }
    return nullptr;
}

const WmbusEngine::KeyRecord* WmbusEngine::resolveKey(
    const DeviceContext& context, std::uint8_t keyId,
    std::uint8_t keyVersion) const {
    if (keyId == 0 && keyVersion == 0) {
        if (!context.hasCurrentKey) {
            return nullptr;
        }
        keyId = context.currentKeyId;
        keyVersion = context.currentKeyVersion;
    }
    for (const KeyRecord& record : context.keys) {
        if (record.id == keyId && record.version == keyVersion) {
            return &record;
        }
    }
    return nullptr;
}

void WmbusEngine::emit(const SecurityEvent& event) {
    events_.push_back(event);
    if (eventSink_) {
        eventSink_(event);
    }
}

void WmbusEngine::emit(EventKind kind, const DeviceAddress& address,
                       std::uint32_t mcr, Err code,
                       const std::string& detail) {
    SecurityEvent event;
    event.kind = kind;
    event.device = address.identityHex();
    event.mcr = mcr;
    event.code = code;
    event.detail = detail;
    emit(event);
}

Err WmbusEngine::registerMeter(const DeviceAddress& address,
                               SecurityMode required) {
    if (required != SecurityMode::Mode5 && required != SecurityMode::Mode7) {
        return Err::InvalidArgument;
    }
    const std::string key = deviceKeyString(address);
    auto it = devices_.find(key);
    if (it == devices_.end()) {
        auto context = std::make_unique<DeviceContext>();
        context->address = address;
        context->required = required;
        devices_.emplace(key, std::move(context));
    } else {
        it->second->required = required;
    }
    return Err::Ok;
}

Err WmbusEngine::provisionKey(const DeviceAddress& address,
                              std::uint8_t keyId, std::uint8_t keyVersion,
                              const Bytes& masterKey16, KeyState state) {
    if (masterKey16.size() != 16) {
        return Err::BadKeyLength;
    }
    DeviceContext* context = findDevice(address);
    if (context == nullptr) {
        auto owned = std::make_unique<DeviceContext>();
        owned->address = address;
        owned->required = SecurityMode::Mode7;
        context = owned.get();
        devices_.emplace(deviceKeyString(address), std::move(owned));
    }

    KeyRecord* existing = nullptr;
    for (KeyRecord& record : context->keys) {
        if (record.id == keyId && record.version == keyVersion) {
            existing = &record;
            break;
        }
    }
    if (existing == nullptr) {
        context->keys.push_back(KeyRecord{});
        existing = &context->keys.back();
        existing->id = keyId;
        existing->version = keyVersion;
    }
    existing->secret = masterKey16;
    existing->state = state;

    context->currentKeyId = keyId;
    context->currentKeyVersion = keyVersion;
    context->hasCurrentKey = true;

    // New key pairing invalidates all replay and fragment state.
    context->mcrWindow.reset();
    reassembler_.resetIdentity(makeFragmentIdentity(address, keyId, keyVersion));
    emit(EventKind::RekeyReset, address, 0, Err::Ok,
         "key provisioned id=" + std::to_string(keyId) +
             " version=" + std::to_string(keyVersion) + " state=" +
             keyStateName(state));
    return Err::Ok;
}

Err WmbusEngine::setKeyState(const DeviceAddress& address,
                             std::uint8_t keyId, std::uint8_t keyVersion,
                             KeyState state) {
    DeviceContext* context = findDevice(address);
    if (context == nullptr) {
        return Err::UnknownDevice;
    }
    KeyRecord* record = resolveKey(*context, keyId, keyVersion);
    if (record == nullptr) {
        return Err::UnknownKeyVersion;
    }
    record->state = state;
    return Err::Ok;
}

Err WmbusEngine::revokeKey(const DeviceAddress& address,
                           std::uint8_t keyId, std::uint8_t keyVersion) {
    return setKeyState(address, keyId, keyVersion, KeyState::Revoked);
}

Err WmbusEngine::rekey(const DeviceAddress& address, std::uint8_t keyId,
                      std::uint8_t keyVersion, const Bytes& masterKey16) {
    return provisionKey(address, keyId, keyVersion, masterKey16,
                       KeyState::Active);
}

bool WmbusEngine::isRegistered(const DeviceAddress& address) const {
    return findDevice(address) != nullptr;
}

SecurityMode WmbusEngine::requiredMode(const DeviceAddress& address) const {
    const DeviceContext* context = findDevice(address);
    return context == nullptr ? SecurityMode::Plain : context->required;
}

McrWindow* WmbusEngine::replayWindow(const DeviceAddress& address) {
    DeviceContext* context = findDevice(address);
    return context == nullptr ? nullptr : &context->mcrWindow;
}

Result<Bytes> WmbusEngine::seal(const DeviceAddress& address,
                               ByteView applicationPayload) {
    return sealOne(address, applicationPayload, SealOptions{});
}

Result<Bytes> WmbusEngine::seal(const DeviceAddress& address,
                               ByteView applicationPayload,
                               const SealOptions& options) {
    return sealOne(address, applicationPayload, options);
}

Result<Bytes> WmbusEngine::sealOne(const DeviceAddress& address,
                                  ByteView applicationPayload,
                                  const SealOptions& options) {
    DeviceContext* context = findDevice(address);
    if (context == nullptr) {
        return Err::UnknownDevice;
    }
    if (applicationPayload.size() == 0) {
        return Err::InvalidArgument;
    }

    FrameBuildSpec spec;
    spec.cField = options.cField;
    spec.address = address;
    spec.tplCi = options.tplCi;
    spec.acc = options.acc;
    spec.status = options.status;

    if (options.mode == SecurityMode::Plain) {
        spec.config = ConfigField{SecurityMode::Plain, 0};
        spec.payload = applicationPayload;
        return buildFrame(spec);
    }

    if (options.mode == SecurityMode::Mode5) {
        KeyRecord* key = resolveKey(*context, options.keyId,
                                    options.keyVersion);
        if (key == nullptr) {
            return Err::NoUsableKey;
        }
        Result<Bytes> ciphertext =
            sealMode5(key->secret, address, options.acc, applicationPayload);
        if (!ciphertext.ok()) {
            return ciphertext.error();
        }
        const std::size_t blocks = ciphertext->size() / 16u;
        if (blocks > 0xFFu) {
            return Err::FrameTooLarge;
        }
        spec.config = ConfigField{SecurityMode::Mode5,
                                  static_cast<Byte>(blocks)};
        spec.payload = ByteView(*ciphertext);
        return buildFrame(spec);
    }

    if (options.mode != SecurityMode::Mode7) {
        return Err::UnsupportedSecurityMode;
    }

    KeyRecord* key = resolveKey(*context, options.keyId, options.keyVersion);
    if (key == nullptr) {
        return Err::UnknownKeyVersion;
    }
    if (key->state == KeyState::Revoked) {
        return Err::KeyRevoked;
    }
    if (key->state == KeyState::Inactive) {
        return Err::KeyInactive;
    }

    std::uint32_t mcr = options.mcr;
    if (options.autoMcr) {
        mcr = context->txMcr;
        ++context->txMcr;
    }

    Result<Mode7Sealed> sealed =
        sealMode7(key->secret, address, mcr, applicationPayload);
    if (!sealed.ok()) {
        return sealed.error();
    }

    AflHeader afl;
    afl.fcl = FclInfo{};
    afl.fcl.mf = options.moreFragments;
    afl.fcl.kld = true;
    afl.fcl.mcrd = true;
    afl.fcl.fid = static_cast<std::uint16_t>(options.fid & kFclFidMask);
    afl.hasKi = true;
    afl.keyId = key->id;
    afl.keyVersion = key->version;
    afl.hasMcr = true;
    afl.mcr = mcr;
    afl.hasMac = true;
    afl.mac = sealed->mac;

    const std::size_t blocks = sealed->ciphertext.size() / 16u;
    if (blocks > 0xFFu) {
        return Err::FrameTooLarge;
    }
    spec.hasAfl = true;
    spec.afl = std::move(afl);
    spec.config = ConfigField{SecurityMode::Mode7, static_cast<Byte>(blocks)};
    spec.payload = ByteView(sealed->ciphertext);
    return buildFrame(spec);
}

Result<std::vector<Bytes>> WmbusEngine::sealFragmented(
    const DeviceAddress& address, ByteView applicationPayload,
    std::size_t chunkPlainBytes) {
    return sealFragmented(address, applicationPayload, chunkPlainBytes,
                          SealOptions{});
}

Result<std::vector<Bytes>> WmbusEngine::sealFragmented(
    const DeviceAddress& address, ByteView applicationPayload,
    std::size_t chunkPlainBytes, const SealOptions& baseOptions) {
    if (baseOptions.mode != SecurityMode::Mode7) {
        return Err::InvalidArgument;
    }
    if (chunkPlainBytes == 0) {
        return Err::InvalidArgument;
    }

    std::vector<Bytes> frames;
    std::size_t offset = 0;
    std::uint16_t index = 0;
    while (offset < applicationPayload.size()) {
        const std::size_t length =
            std::min(chunkPlainBytes, applicationPayload.size() - offset);
        const bool last = (offset + length == applicationPayload.size());

        SealOptions options = baseOptions;
        options.autoMcr = true;
        options.fid = index;
        options.moreFragments = !last;

        ByteView chunk(applicationPayload.data() + offset, length);
        Result<Bytes> frame = sealOne(address, chunk, options);
        if (!frame.ok()) {
            return frame.error();
        }
        frames.push_back(std::move(*frame));

        offset += length;
        ++index;
        if (index > kFclFidMask) {
            return Err::FragmentTooLarge;
        }
    }
    return Result<std::vector<Bytes>>(std::move(frames));
}

Result<WmbusEngine::ReceiveOutcome> WmbusEngine::receive(ByteView rawFrame) {
    Result<Frame> parsed = parseFrame(rawFrame);
    if (!parsed.ok()) {
        DeviceAddress bestEffort;
        const bool hasAddress = peekDeviceAddress(rawFrame, &bestEffort);
        const Err code = parsed.error();
        if (code == Err::AflMissingMac) {
            emit(EventKind::ModeDowngrade, hasAddress ? bestEffort : DeviceAddress{},
                 0, code, "AFL MAC missing or frame truncated before MAC");
        } else {
            emit(EventKind::LengthViolation,
                 hasAddress ? bestEffort : DeviceAddress{}, 0, code,
                 errString(code));
        }
        ++rejectedFrames_;
        return code;
    }

    Frame frame = std::move(*parsed);
    const DeviceAddress address = frame.dll.address();
    DeviceContext* context = findDevice(address);
    if (context == nullptr) {
        emit(EventKind::DeviceUnknown, address, 0, Err::UnknownDevice,
             "no policy/key context for device");
        ++rejectedFrames_;
        return Err::UnknownDevice;
    }

    const SecurityMode frameMode = frame.tpl.config.mode;

    // Invariant 1: security-mode downgrade blocking.
    if (context->required == SecurityMode::Mode7) {
        if (frameMode != SecurityMode::Mode7) {
            emit(EventKind::ModeDowngrade, address, 0, Err::ModeDowngrade,
                 std::string("mandatory mode7 device received ") +
                     securityModeName(frameMode));
            ++rejectedFrames_;
            return Err::ModeDowngrade;
        }
        if (!frame.hasAfl || !frame.afl.hasMac ||
            frame.afl.mac.size() != kAflMacSize ||
            !frame.afl.fcl.kld || !frame.afl.fcl.mcrd) {
            emit(EventKind::ModeDowngrade, address, frame.afl.mcr,
                 Err::MissingAuthentication,
                 "mode7 frame without complete AFL MAC/MCR/KI");
            ++rejectedFrames_;
            return Err::MissingAuthentication;
        }
    } else if (context->required == SecurityMode::Mode5) {
        if (frameMode == SecurityMode::Plain) {
            emit(EventKind::ModeDowngrade, address, 0, Err::ModeDowngrade,
                 "mode5-policy device received plaintext mode0 frame");
            ++rejectedFrames_;
            return Err::ModeDowngrade;
        }
    }

    Bytes applicationChunk;
    std::uint32_t authenticatedMcr = 0;

    if (frameMode == SecurityMode::Plain) {
        applicationChunk = Bytes(frame.payload().begin(), frame.payload().end());
    } else if (frameMode == SecurityMode::Mode5) {
        KeyRecord* key = resolveKey(*context, 0, 0);
        if (key == nullptr) {
            emit(EventKind::KeyVersionRejected, address, 0,
                 Err::NoUsableKey, "no active mode5 master key");
            ++rejectedFrames_;
            return Err::NoUsableKey;
        }
        Result<Bytes> opened =
            openMode5(key->secret, address, frame.tpl.acc, frame.payload());
        if (!opened.ok()) {
            const EventKind kind = opened.error() == Err::BadMarker
                                       ? EventKind::MarkerFailure
                                       : EventKind::LengthViolation;
            emit(kind, address, 0, opened.error(), errString(opened.error()));
            ++rejectedFrames_;
            return opened.error();
        }
        applicationChunk = std::move(*opened);
    } else {
        const std::uint8_t keyId = frame.afl.keyId;
        const std::uint8_t keyVersion = frame.afl.keyVersion;
        authenticatedMcr = frame.afl.mcr;

        KeyRecord* key = resolveKey(*context, keyId, keyVersion);
        if (key == nullptr) {
            emit(EventKind::KeyVersionRejected, address, authenticatedMcr,
                 Err::UnknownKeyVersion,
                 "KI key id=" + std::to_string(keyId) + " version=" +
                     std::to_string(keyVersion) + " is not provisioned");
            ++rejectedFrames_;
            return Err::UnknownKeyVersion;
        }
        if (key->state == KeyState::Revoked) {
            emit(EventKind::KeyVersionRejected, address, authenticatedMcr,
                 Err::KeyRevoked,
                 "key id=" + std::to_string(keyId) + " version=" +
                     std::to_string(keyVersion) + " revoked");
            ++rejectedFrames_;
            return Err::KeyRevoked;
        }
        if (key->state == KeyState::Inactive) {
            emit(EventKind::KeyVersionRejected, address, authenticatedMcr,
                 Err::KeyInactive,
                 "key id=" + std::to_string(keyId) + " version=" +
                     std::to_string(keyVersion) + " inactive");
            ++rejectedFrames_;
            return Err::KeyInactive;
        }

        // Authenticate first. The MCR window is touched only after this call
        // succeeds (and after decryption/marker validation below).
        Result<Bytes> opened =
            openMode7(key->secret, address, authenticatedMcr,
                      frame.payload(), ByteView(frame.afl.mac));
        if (!opened.ok()) {
            if (opened.error() == Err::BadMac) {
                emit(EventKind::MacVerifyFailed, address, authenticatedMcr,
                     Err::BadMac, "truncated CMAC mismatch");
            } else if (opened.error() == Err::BadMarker ||
                       opened.error() == Err::BadPadding) {
                emit(EventKind::MarkerFailure, address, authenticatedMcr,
                     opened.error(), errString(opened.error()));
            } else {
                emit(EventKind::LengthViolation, address, authenticatedMcr,
                     opened.error(), errString(opened.error()));
            }
            ++rejectedFrames_;
            return opened.error();
        }
        applicationChunk = std::move(*opened);

        // MAC verified and payload recovered: now admit the counter.
        const Err replayError = context->mcrWindow.admit(authenticatedMcr);
        if (replayError != Err::Ok) {
            EventKind kind = EventKind::ReplayDuplicate;
            if (replayError == Err::McrRollback) {
                kind = EventKind::ReplayRollback;
            } else if (replayError == Err::McrWrapLocked) {
                kind = EventKind::McrWrap;
            }
            emit(kind, address, authenticatedMcr, replayError,
                 errString(replayError));
            ++rejectedFrames_;
            return replayError;
        }
    }

    ReceiveOutcome outcome;
    outcome.frame = std::move(frame);
    outcome.mode = frameMode;
    outcome.mcr = authenticatedMcr;

    if (frameMode == SecurityMode::Mode7) {
        const FragmentIdentity identity =
            makeFragmentIdentity(address, outcome.frame.afl.keyId,
                                 outcome.frame.afl.keyVersion);
        FragmentInput fragment;
        fragment.identity = identity;
        fragment.fid = outcome.frame.afl.fcl.fid;
        fragment.moreFragments = outcome.frame.afl.fcl.mf;
        fragment.chunk = std::move(applicationChunk);

        Result<ReassemblyOutput> reassembled = reassembler_.submit(fragment);
        if (!reassembled.ok()) {
            emit(EventKind::FragmentRejected, address, authenticatedMcr,
                 reassembled.error(), errString(reassembled.error()));
            ++rejectedFrames_;
            return reassembled.error();
        }

        outcome.fid = fragment.fid;
        outcome.moreFragments = fragment.moreFragments;
        outcome.complete = reassembled->complete;
        outcome.message = std::move(reassembled->message);
    } else {
        outcome.complete = true;
        outcome.message = std::move(applicationChunk);
    }

    ++acceptedFrames_;
    return Result<ReceiveOutcome>(std::move(outcome));
}

} // namespace wmbus

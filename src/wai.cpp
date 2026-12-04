#include "wapi/wai.hpp"
#include <cstring>

namespace wapi {

namespace {

uint16_t loadBe16(const uint8_t* p) noexcept {
    return uint16_t((uint16_t(p[0]) << 8) | p[1]);
}

void storeBe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = uint8_t(v >> 8);
    p[1] = uint8_t(v);
}

WaiType mapType(uint8_t raw, bool& ok) noexcept {
    ok = true;
    switch (raw) {
        case 1: return WaiType::kUnicast;
        case 2: return WaiType::kMulticast;
        default: ok = false; return WaiType::kUnicast;
    }
}

WaiSubtype mapSubtype(uint8_t raw, bool& ok) noexcept {
    ok = true;
    switch (raw) {
        case 1: return WaiSubtype::kAuthActivation;
        case 2: return WaiSubtype::kAccessAuthRequest;
        case 3: return WaiSubtype::kAccessAuthResponse;
        case 4: return WaiSubtype::kUnicastKeyNegotiation;
        case 5: return WaiSubtype::kMulticastKeyAnnouncement;
        default: ok = false; return WaiSubtype::kAuthActivation;
    }
}

}  // namespace

Status parseWaiHeader(const uint8_t* frame, std::size_t len, WaiHeader& out) noexcept {
    if (frame == nullptr) return Status::kInvalidArgument;
    if (len < kWaiHeaderSize) return Status::kShortBuffer;

    out.version = loadBe16(frame + 0);
    if (out.version != kWaiVersion) return Status::kBadVersion;

    bool typeOk = false, subOk = false;
    out.type = mapType(frame[2], typeOk);
    if (!typeOk) return Status::kUnknownType;
    out.subtype = mapSubtype(frame[3], subOk);
    if (!subOk) return Status::kUnknownSubtype;

    out.reserved = frame[4];
    if (out.reserved != 0) return Status::kBadReserved;

    const uint8_t flags = frame[5];
    if ((flags & ~kWaiFlagMoreFragments) != 0) return Status::kBadReserved;
    out.moreFragments = (flags & kWaiFlagMoreFragments) != 0;

    out.packetSequence = loadBe16(frame + 6);
    out.fragmentSequence = loadBe16(frame + 8);
    return Status::kOk;
}

Status encodeWaiHeader(const WaiHeader& hdr, uint8_t out[kWaiHeaderSize]) noexcept {
    if (out == nullptr) return Status::kInvalidArgument;
    storeBe16(out + 0, hdr.version);
    out[2] = static_cast<uint8_t>(hdr.type);
    out[3] = static_cast<uint8_t>(hdr.subtype);
    out[4] = 0;
    out[5] = hdr.moreFragments ? kWaiFlagMoreFragments : 0;
    storeBe16(out + 6, hdr.packetSequence);
    storeBe16(out + 8, hdr.fragmentSequence);
    return Status::kOk;
}

Status parseWaiBinding(const uint8_t* payload,
                       std::size_t len,
                       WaiBinding& out) noexcept {
    if (payload == nullptr || len < kWaiBindingSize)
        return Status::kShortBuffer;
    std::memcpy(out.challenge.data(), payload, kChallengeSize);
    std::memcpy(out.keyId.data(), payload + kChallengeSize, kKeyIdSize);
    return Status::kOk;
}

WaiReassembler::WaiReassembler(std::size_t maxTotalPayload,
                               std::size_t maxFragments) noexcept
    : maxTotalPayload_(maxTotalPayload), maxFragments_(maxFragments) {}

void WaiReassembler::clear() {
    contexts_.clear();
}

Status WaiReassembler::checkStateTransition(WaiType type, WaiSubtype subtype) {
    (void)type;
    switch (subtype) {
        case WaiSubtype::kAuthActivation:
            if (phase_ != Phase::kIdle) return Status::kIllegalStateTransition;
            phase_ = Phase::kActivated;
            break;
        case WaiSubtype::kAccessAuthRequest:
            if (phase_ != Phase::kActivated &&
                phase_ != Phase::kAccessAuthRequested)
                return Status::kIllegalStateTransition;
            // A request may be retransmitted while awaiting its response.
            phase_ = Phase::kAccessAuthRequested;
            break;
        case WaiSubtype::kAccessAuthResponse:
            if (phase_ != Phase::kActivated &&
                phase_ != Phase::kAccessAuthRequested)
                return Status::kIllegalStateTransition;
            phase_ = Phase::kAccessAuthenticated;
            break;
        case WaiSubtype::kUnicastKeyNegotiation:
            if (phase_ != Phase::kAccessAuthenticated &&
                phase_ != Phase::kUnicastEstablished)
                return Status::kIllegalStateTransition;
            phase_ = Phase::kUnicastEstablished;
            break;
        case WaiSubtype::kMulticastKeyAnnouncement:
            if (type != WaiType::kMulticast)
                return Status::kUnknownType;
            if (phase_ != Phase::kUnicastEstablished &&
                phase_ != Phase::kMulticastAnnounced)
                return Status::kIllegalStateTransition;
            phase_ = Phase::kMulticastAnnounced;
            break;
    }
    return Status::kOk;
}

Status WaiReassembler::ingest(const uint8_t* frame, std::size_t len, WaiMessage& out) {
    WaiHeader hdr;
    Status st = parseWaiHeader(frame, len, hdr);
    if (st != Status::kOk) return st;

    const std::size_t payloadLen = len - kWaiHeaderSize;
    if (payloadLen < kWaiBindingSize) return Status::kShortBuffer;

    WaiBinding binding;
    st = parseWaiBinding(frame + kWaiHeaderSize, payloadLen, binding);
    if (st != Status::kOk) return st;

    // A new packet sequence must strictly exceed the last completed one.
    auto existing = contexts_.find(hdr.packetSequence);
    const bool isNew = (existing == contexts_.end());
    if (isNew) {
        if (haveLastCompleted_ &&
            !(hdr.packetSequence > lastCompleted_)) {
            return hdr.packetSequence == lastCompleted_
                       ? Status::kReplay
                       : Status::kPnRollback;
        }
        if (hdr.fragmentSequence != 0)
            return Status::kOutOfOrderFragment;
    }

    if (isNew) {
        Context ctx;
        ctx.firstHeader = hdr;
        ctx.binding = binding;
        ctx.fragments.resize(maxFragments_);
        contexts_.emplace(hdr.packetSequence, std::move(ctx));
        existing = contexts_.find(hdr.packetSequence);
    }

    Context& ctx = existing->second;

    // All fragments must keep fixed header/binding attributes consistent.
    if (ctx.firstHeader.type != hdr.type ||
        ctx.firstHeader.subtype != hdr.subtype ||
        ctx.firstHeader.version != hdr.version) {
        contexts_.erase(hdr.packetSequence);
        return Status::kBindingMismatch;
    }
    if (std::memcmp(ctx.binding.challenge.data(), binding.challenge.data(),
                    kChallengeSize) != 0 ||
        std::memcmp(ctx.binding.keyId.data(), binding.keyId.data(),
                    kKeyIdSize) != 0) {
        contexts_.erase(hdr.packetSequence);
        return Status::kBindingMismatch;
    }

    if (hdr.fragmentSequence >= maxFragments_) {
        contexts_.erase(hdr.packetSequence);
        return Status::kBadFragment;
    }

    // Strict in-order delivery. Any gap or re-arrival is rejected.
    if (hdr.fragmentSequence != ctx.receivedFragments) {
        contexts_.erase(hdr.packetSequence);
        // A sequence number already consumed is overlapping/retransmitted data;
        // a strictly future number with a gap is out-of-order forgery.
        if (hdr.fragmentSequence <= ctx.receivedFragments)
            return Status::kOverlapFragment;
        return Status::kOutOfOrderFragment;
    }

    // Defensive: an already-populated slot at the expected index means the
    // fragment overlaps previously accepted data (e.g. a retransmitted final).
    if (!ctx.fragments[hdr.fragmentSequence].empty()) {
        contexts_.erase(hdr.packetSequence);
        return Status::kOverlapFragment;
    }

    // Once a final fragment was seen, no more fragments are legal.
    if (ctx.sawFinal) {
        contexts_.erase(hdr.packetSequence);
        return Status::kOverlapFragment;
    }

    if (ctx.totalBytes + payloadLen > maxTotalPayload_) {
        contexts_.erase(hdr.packetSequence);
        return Status::kBadLength;
    }

    ctx.fragments[hdr.fragmentSequence].assign(
        frame + kWaiHeaderSize, frame + len);
    ctx.receivedFragments++;
    ctx.totalBytes += payloadLen;
    if (!hdr.moreFragments) ctx.sawFinal = true;

    if (hdr.moreFragments) return Status::kOk;

    // Final fragment received: assemble and validate state transition.
    st = checkStateTransition(ctx.firstHeader.type, ctx.firstHeader.subtype);
    if (st != Status::kOk) {
        contexts_.erase(hdr.packetSequence);
        return st;
    }

    out.header = ctx.firstHeader;
    out.payload.clear();
    out.payload.reserve(ctx.totalBytes);
    for (std::size_t i = 0; i < ctx.receivedFragments; ++i)
        out.payload.insert(out.payload.end(),
                           ctx.fragments[i].begin(), ctx.fragments[i].end());

    haveLastCompleted_ = true;
    lastCompleted_ = hdr.packetSequence;
    contexts_.erase(hdr.packetSequence);
    return Status::kOk;
}

}  // namespace wapi

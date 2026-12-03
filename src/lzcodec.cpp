#include "erofsmini/lzcodec.h"

#include <algorithm>
#include <cstring>

namespace erofsmini {

namespace {

constexpr uint8_t METHOD_RAW = 0;
constexpr uint8_t METHOD_LZ = 1;
constexpr uint8_t TOKEN_END = 0xFF;
constexpr uint8_t TOKEN_LONG = 0xFE;
constexpr uint16_t MAX_DISTANCE = 4096;
constexpr uint32_t MIN_MATCH = 3;
constexpr uint32_t SHORT_MAX = 258;             // token 0x80..0xFD -> 3..258
constexpr uint32_t LONG_BASE = 259;
constexpr uint32_t LONG_MAX = LONG_BASE + 0xFFFF;

void putU16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
}

void putU32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i)
        v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFF));
}

} // namespace

Compressed compressCluster(const uint8_t* data, size_t len) {
    std::vector<uint8_t> lz;
    lz.reserve(5 + len);
    lz.push_back(METHOD_LZ);
    putU32(lz, static_cast<uint32_t>(len));

    // Deterministic hash chains: 4096 buckets, head + per-position next link.
    std::vector<int32_t> head(4096, -1);
    std::vector<int32_t> nxt(len > 0 ? len : 1, -1);

    auto hash3 = [&](size_t pos) -> uint16_t {
        uint32_t h = static_cast<uint32_t>(data[pos]) * 2654435761u +
                     static_cast<uint32_t>(data[pos + 1]) * 40503u +
                     static_cast<uint32_t>(data[pos + 2]) * 65537u;
        return static_cast<uint16_t>(h & 0x0FFF);
    };

    auto flushLiterals = [&](size_t begin, size_t end) {
        size_t p = begin;
        while (p < end) {
            size_t run = std::min<size_t>(128, end - p);
            lz.push_back(static_cast<uint8_t>(run - 1));
            size_t base = lz.size();
            lz.resize(base + run);
            std::memcpy(lz.data() + base, data + p, run);
            p += run;
        }
    };

    size_t pos = 0;
    size_t literal_start = 0;

    while (pos + MIN_MATCH <= len) {
        uint16_t h = hash3(pos);
        int32_t cand = head[h];

        uint32_t best_len = 0;
        size_t best_off = 0;

        for (int probes = 0; cand >= 0 && probes < 64; ++probes) {
            size_t off = pos - static_cast<size_t>(cand);
            if (off > MAX_DISTANCE) break;
            uint32_t max_len =
                static_cast<uint32_t>(std::min<size_t>(LONG_MAX, len - pos));
            uint32_t ml = 0;
            while (ml < max_len && data[cand + ml] == data[pos + ml]) ++ml;
            if (ml > best_len) {
                best_len = ml;
                best_off = off;
            }
            if (ml >= LONG_MAX) break;
            cand = nxt[static_cast<size_t>(cand)];
        }

        nxt[pos] = head[h];
        head[h] = static_cast<int32_t>(pos);

        if (best_len >= MIN_MATCH) {
            flushLiterals(literal_start, pos);
            uint32_t remaining = best_len;
            while (remaining > 0) {
                uint32_t chunk = std::min(remaining, LONG_MAX);
                if (chunk <= SHORT_MAX) {
                    lz.push_back(static_cast<uint8_t>(0x80 + (chunk - MIN_MATCH)));
                    putU16(lz, static_cast<uint16_t>(best_off));
                } else {
                    uint32_t encoded = chunk - LONG_BASE;
                    lz.push_back(TOKEN_LONG);
                    lz.push_back(static_cast<uint8_t>(encoded & 0xFF));
                    lz.push_back(static_cast<uint8_t>((encoded >> 8) & 0xFF));
                    putU16(lz, static_cast<uint16_t>(best_off));
                }
                remaining -= chunk;
            }
            // Index covered positions to keep future matches deterministic.
            for (uint32_t k = 1; k < best_len && pos + k + MIN_MATCH <= len; ++k) {
                size_t p = pos + k;
                uint16_t hh = hash3(p);
                nxt[p] = head[hh];
                head[hh] = static_cast<int32_t>(p);
            }
            pos += best_len;
            literal_start = pos;
        } else {
            ++pos;
        }
    }
    flushLiterals(literal_start, len);
    lz.push_back(TOKEN_END);

    std::vector<uint8_t> raw;
    raw.reserve(5 + len);
    raw.push_back(METHOD_RAW);
    putU32(raw, static_cast<uint32_t>(len));
    raw.resize(5 + len);
    std::memcpy(raw.data() + 5, data, len);

    Compressed result;
    if (lz.size() < raw.size()) {
        result.frame = std::move(lz);
        result.raw = false;
    } else {
        result.frame = std::move(raw);
        result.raw = true;
    }
    return result;
}

bool decompressFrame(const uint8_t* frame, size_t frame_len,
                     std::vector<uint8_t>& out) {
    if (frame_len < 5) return false;
    uint32_t original = 0;
    for (int i = 0; i < 4; ++i)
        original |= static_cast<uint32_t>(frame[1 + i]) << (8 * i);
    Decoder dec(original, 0, nullptr, 0);
    if (!dec.feed(frame, frame_len)) return false;
    if (!dec.finished() || dec.produced() != original) return false;
    out = dec.output();
    return true;
}

Decoder::Decoder(uint32_t capacity, size_t skip, uint8_t* take_dst, size_t take)
    : capacity_(capacity), skip_(skip), take_dst_(take_dst), take_(take) {
    window_.reserve(capacity);
}

bool Decoder::emitByte(uint8_t b) {
    if (produced_ >= capacity_) return false;
    window_.push_back(b);
    if (produced_ >= skip_ && taken_ < take_) take_dst_[taken_++] = b;
    ++produced_;
    return true;
}

bool Decoder::emitMatch(uint16_t distance, uint32_t length) {
    if (distance == 0 || distance > window_.size()) return false;
    for (uint32_t i = 0; i < length; ++i) {
        uint8_t b = window_[window_.size() - distance];
        if (!emitByte(b)) return false;
    }
    return true;
}

bool Decoder::feed(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (phase_ == PHASE_DONE) return true; // ignore pcluster padding
        if (!step(data[i])) {
            phase_ = PHASE_ERROR;
            return false;
        }
    }
    return phase_ != PHASE_ERROR;
}

bool Decoder::step(uint8_t b) {
    switch (phase_) {
    case PHASE_HEADER:
        header_[header_idx_++] = b;
        if (header_idx_ == 5) {
            method_ = header_[0];
            original_len_ = 0;
            for (int i = 0; i < 4; ++i)
                original_len_ |=
                    static_cast<uint32_t>(header_[1 + i]) << (8 * i);
            if (original_len_ > capacity_ ||
                (method_ != METHOD_RAW && method_ != METHOD_LZ))
                return false;
            if (original_len_ == 0) {
                phase_ = PHASE_DONE;
            } else {
                phase_ = (method_ == METHOD_RAW) ? PHASE_RAW : PHASE_TOKEN;
            }
        }
        return true;

    case PHASE_RAW:
        ++raw_seen_;
        if (!emitByte(b)) return false;
        if (raw_seen_ == original_len_) phase_ = PHASE_DONE;
        return true;

    case PHASE_LITERAL:
        if (!emitByte(b)) return false;
        if (--arg_left_ == 0) phase_ = PHASE_TOKEN;
        return true;

    case PHASE_LONG_LEN:
        arg_[arg_idx_++] = b;
        if (arg_idx_ == 2) {
            uint32_t extra = static_cast<uint32_t>(arg_[0]) |
                             (static_cast<uint32_t>(arg_[1]) << 8);
            match_len_ = LONG_BASE + extra;
            arg_idx_ = 0;
            phase_ = PHASE_MATCH_DIST;
        }
        return true;

    case PHASE_MATCH_DIST:
        arg_[arg_idx_++] = b;
        if (arg_idx_ == 2) {
            match_dist_ = static_cast<uint16_t>(arg_[0]) |
                          (static_cast<uint16_t>(arg_[1]) << 8);
            if (!emitMatch(match_dist_, match_len_)) return false;
            arg_idx_ = 0;
            phase_ = PHASE_TOKEN;
        }
        return true;

    case PHASE_TOKEN:
        if (b < 0x80) {
            arg_left_ = static_cast<uint32_t>(b) + 1;
            phase_ = PHASE_LITERAL;
        } else if (b == TOKEN_END) {
            if (produced_ != original_len_) return false;
            phase_ = PHASE_DONE;
        } else if (b == TOKEN_LONG) {
            arg_idx_ = 0;
            phase_ = PHASE_LONG_LEN;
        } else {
            match_len_ = static_cast<uint32_t>(b - 0x80) + MIN_MATCH;
            arg_idx_ = 0;
            phase_ = PHASE_MATCH_DIST;
        }
        return true;

    case PHASE_DONE:
    case PHASE_ERROR:
        return false;
    }
    return false;
}

} // namespace erofsmini

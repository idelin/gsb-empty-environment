#include "webp_guard/webp_guard.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

Bytes& operator+=(Bytes& target, const Bytes& part) {
    target.insert(target.end(), part.begin(), part.end());
    return target;
}

int g_failures = 0;
int g_checks = 0;

void put_u8(Bytes& out, uint8_t value) {
    out.push_back(value);
}

void put_u16(Bytes& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
}

void put_u24(Bytes& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
}

void put_u32(Bytes& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
}

void put_tag(Bytes& out, const char* tag) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>(tag[i]));
    }
}

void put_u32_at(Bytes& out, size_t offset, uint32_t value) {
    out[offset] = static_cast<uint8_t>(value & 0xFFu);
    out[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    out[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    out[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

size_t find_chunk_size_offset(const Bytes& file, const char* tag) {
    for (size_t i = 12; i + 8 <= file.size();) {
        bool match = true;
        for (int j = 0; j < 4; ++j) {
            if (file[i + static_cast<size_t>(j)] !=
                static_cast<uint8_t>(tag[j])) {
                match = false;
                break;
            }
        }
        const uint32_t chunk_size =
            static_cast<uint32_t>(file[i + 4]) |
            (static_cast<uint32_t>(file[i + 5]) << 8) |
            (static_cast<uint32_t>(file[i + 6]) << 16) |
            (static_cast<uint32_t>(file[i + 7]) << 24);
        if (match) {
            return i + 4;
        }
        i += 8u + chunk_size + (chunk_size & 1u);
    }
    return 0;
}

Bytes make_chunk(const char* tag, const Bytes& payload, uint8_t padding = 0x00) {
    Bytes chunk;
    put_tag(chunk, tag);
    put_u32(chunk, static_cast<uint32_t>(payload.size()));
    chunk.insert(chunk.end(), payload.begin(), payload.end());
    if ((payload.size() & 1u) != 0u) {
        chunk.push_back(padding);
    }
    return chunk;
}

Bytes make_riff(const Bytes& chunks) {
    Bytes file;
    put_tag(file, "RIFF");
    put_u32(file, static_cast<uint32_t>(4u + chunks.size()));
    put_tag(file, "WEBP");
    file.insert(file.end(), chunks.begin(), chunks.end());
    return file;
}

Bytes vp8_bitstream(uint32_t width, uint32_t height) {
    Bytes data;
    put_u8(data, 0x00);
    put_u8(data, 0x00);
    put_u8(data, 0x01);
    put_u8(data, 0x9D);
    put_u8(data, 0x01);
    put_u8(data, 0x2A);
    put_u16(data, static_cast<uint16_t>(width & 0x3FFFu));
    put_u16(data, static_cast<uint16_t>(height & 0x3FFFu));
    return data;
}

Bytes vp8l_bitstream(uint32_t width, uint32_t height, bool alpha = false,
                     uint32_t version = 0) {
    const uint32_t bits = ((width - 1u) & 0x3FFFu) |
                          (((height - 1u) & 0x3FFFu) << 14u) |
                          ((alpha ? 1u : 0u) << 28) |
                          ((version & 0x7u) << 29u);
    Bytes data;
    put_u8(data, 0x2F);
    put_u32(data, bits);
    return data;
}

Bytes vp8x_chunk(uint8_t flags, uint32_t width, uint32_t height) {
    Bytes payload;
    put_u8(payload, flags);
    put_u8(payload, 0);
    put_u8(payload, 0);
    put_u8(payload, 0);
    put_u24(payload, width - 1u);
    put_u24(payload, height - 1u);
    return make_chunk("VP8X", payload);
}

Bytes anim_chunk() {
    Bytes payload;
    put_u32(payload, 0xFFFFFFFFu);
    put_u16(payload, 0);
    return make_chunk("ANIM", payload);
}

Bytes anmf_chunk(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 const Bytes& subchunks) {
    Bytes payload;
    put_u24(payload, x);
    put_u24(payload, y);
    put_u24(payload, w - 1u);
    put_u24(payload, h - 1u);
    put_u24(payload, 100u);
    put_u8(payload, 0);
    payload.insert(payload.end(), subchunks.begin(), subchunks.end());
    return make_chunk("ANMF", payload);
}

Bytes alph_chunk(uint8_t control, uint32_t data_length) {
    Bytes payload;
    put_u8(payload, control);
    payload.insert(payload.end(), data_length, 0xABu);
    return make_chunk("ALPH", payload);
}

void expect_ok(const Bytes& file, const webp_guard::Policy& policy,
               const std::string& name) {
    ++g_checks;
    const webp_guard::Result result = webp_guard::audit(file, policy);
    if (!result.ok) {
        ++g_failures;
        std::printf("[FAIL] %s: expected OK, got %s (%s)\n", name.c_str(),
                    webp_guard::error_code_name(result.code), result.message);
    }
}

void expect_err(const Bytes& file, webp_guard::ErrorCode expected,
                const webp_guard::Policy& policy, const std::string& name) {
    ++g_checks;
    const webp_guard::Result result = webp_guard::audit(file, policy);
    if (result.ok || result.code != expected) {
        ++g_failures;
        std::printf("[FAIL] %s: expected %s, got %s (%s)\n", name.c_str(),
                    webp_guard::error_code_name(expected),
                    webp_guard::error_code_name(result.code), result.message);
    }
}

void expect_ok(const Bytes& file, const std::string& name) {
    expect_ok(file, webp_guard::Policy{}, name);
}

void expect_err(const Bytes& file, webp_guard::ErrorCode expected,
                const std::string& name) {
    expect_err(file, expected, webp_guard::Policy{}, name);
}

void run_valid_cases() {
    {
        Bytes file = make_riff(make_chunk("VP8 ", vp8_bitstream(25, 17)));
        webp_guard::Result result = webp_guard::audit(file);
        expect_ok(file, "simple lossy VP8 ");
        ++g_checks;
        if (result.width != 25u || result.height != 17u || result.animated) {
            ++g_failures;
            std::printf("[FAIL] simple lossy dimensions/flags\n");
        }
    }
    {
        Bytes file = make_riff(make_chunk("VP8L", vp8l_bitstream(30, 20)));
        webp_guard::Result result = webp_guard::audit(file);
        expect_ok(file, "simple lossless VP8L");
        ++g_checks;
        if (result.width != 30u || result.height != 20u || result.alpha) {
            ++g_failures;
            std::printf("[FAIL] simple lossless dimensions/flags\n");
        }
    }
    {
        Bytes chunks;
        chunks += vp8x_chunk(0x10, 32, 24);
        chunks += alph_chunk(0x00, 32u * 24u);
        chunks += make_chunk("VP8L", vp8l_bitstream(32, 24, true));
        expect_ok(make_riff(chunks), "VP8X + raw ALPH + VP8L");
    }
    {
        Bytes iccp;
        iccp.insert(iccp.end(), 5, 0x11u);
        Bytes exif;
        exif.insert(exif.end(), 8, 0x22u);
        Bytes xmp;
        xmp.insert(xmp.end(), 3, 0x33u);
        Bytes chunks;
        chunks += vp8x_chunk(0x20 | 0x08 | 0x04, 40, 30);
        chunks += make_chunk("ICCP", iccp);
        chunks += make_chunk("VP8 ", vp8_bitstream(40, 30));
        chunks += make_chunk("EXIF", exif);
        chunks += make_chunk("XMP", xmp);
        expect_ok(make_riff(chunks), "VP8X + ICCP/EXIF/XMP with odd zero padding");
    }
    {
        Bytes frame1;
        frame1 += alph_chunk(0x00, 16u * 12u);
        frame1 += make_chunk("VP8L", vp8l_bitstream(16, 12, true));
        Bytes frame2;
        frame2 += make_chunk("VP8 ", vp8_bitstream(16, 12));
        Bytes chunks;
        chunks += vp8x_chunk(0x02 | 0x10, 32, 24);
        chunks += anim_chunk();
        chunks += anmf_chunk(0, 0, 16, 12, frame1);
        chunks += anmf_chunk(16, 0, 16, 12, frame2);
        Bytes file = make_riff(chunks);
        webp_guard::Result result = webp_guard::audit(file);
        expect_ok(file, "animated VP8X with ALPH and two ANMF frames");
        ++g_checks;
        if (!result.ok || !result.animated || !result.alpha ||
            result.frame_count != 2u) {
            ++g_failures;
            std::printf("[FAIL] animation metadata frames=%u alpha=%d\n",
                        result.frame_count, static_cast<int>(result.alpha));
        }
    }
    {
        Bytes frame;
        frame += make_chunk("VP8 ", vp8_bitstream(10, 10));
        Bytes chunks;
        chunks += vp8x_chunk(0x02, 10, 10);
        chunks += anim_chunk();
        chunks += anmf_chunk(0, 0, 10, 10, frame);
        expect_ok(make_riff(chunks), "animated VP8X without ALPH flag");
    }
    {
        Bytes chunks;
        chunks += vp8x_chunk(0x10, 8, 8);
        chunks += alph_chunk(0x01, 4);
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        expect_ok(make_riff(chunks), "lossless-compressed ALPH length unconstrained");
    }
    {
        webp_guard::Policy permissive = webp_guard::Policy{};
        permissive.reject_unknown_chunks = false;
        Bytes private_payload;
        private_payload.insert(private_payload.end(), 4, 0x77u);
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 4, 4);
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        chunks += make_chunk("prVt", private_payload);
        expect_ok(make_riff(chunks), permissive,
                  "unknown chunk tolerated when policy allows it");
    }
}

void run_attack_cases() {
    {
        Bytes file = make_riff(make_chunk("VP8 ", vp8_bitstream(10, 10)));
        const char* payload = "<html>polyglot</html>";
        file.insert(file.end(), payload, payload + 19);
        expect_err(file, webp_guard::ErrorCode::kRiffSizeMismatch,
                   "tail polyglot: riff_size smaller than file_size");
    }
    {
        Bytes file = make_riff(make_chunk("VP8 ", vp8_bitstream(10, 10)));
        put_u32_at(file, 4, 0xFFFFFFFFu);
        expect_err(file, webp_guard::ErrorCode::kRiffSizeMismatch,
                   "riff_size 32-bit wrap does not match file_size");
    }
    {
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 4, 4);
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes file = make_riff(chunks);
        const size_t size_field = find_chunk_size_offset(file, "VP8 ");
        put_u32_at(file, size_field, 0xFFFFFFFFu);
        expect_err(file, webp_guard::ErrorCode::kChunkOutOfBounds,
                   "chunk_size 32-bit wrap exceeds container");
    }
    {
        Bytes odd_payload;
        odd_payload.insert(odd_payload.end(), 3, 0x01u);
        Bytes chunks;
        chunks += vp8x_chunk(0x04, 4, 4);
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        chunks += make_chunk("XMP", odd_payload, 0xAA);
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kPaddingNonZero,
                   "non-zero odd-chunk padding hides a covert byte");
    }
    {
        Bytes odd_payload;
        odd_payload.insert(odd_payload.end(), 3, 0x01u);
        Bytes chunks;
        chunks += vp8x_chunk(0x04, 4, 4);
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes xmp = make_chunk("XMP", odd_payload);
        xmp.pop_back();
        chunks += xmp;
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kPaddingMissing,
                   "odd-sized chunk at EOF missing alignment padding");
    }
    {
        Bytes exif;
        exif.insert(exif.end(), 4, 0x00u);
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 8, 8);
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        chunks += make_chunk("EXIF", exif);
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kFlagChunkMismatch,
                   "EXIF chunk smuggled while VP8X EXIF flag is clear");
    }
    {
        Bytes chunks;
        chunks += vp8x_chunk(0x20, 8, 8);
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kFlagChunkMismatch,
                   "ICCP flag set but ICCP chunk missing");
    }
    {
        Bytes frame;
        frame += make_chunk("VP8 ", vp8_bitstream(8, 8));
        Bytes chunks;
        chunks += vp8x_chunk(0x02, 10, 10);
        chunks += anim_chunk();
        chunks += anmf_chunk(4, 4, 8, 8, frame);
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kAnmfFrameOutOfBounds,
                   "ANMF frame rectangle exceeds canvas");
    }
    {
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 16, 16);
        chunks += make_chunk("VP8L", vp8l_bitstream(15, 16));
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kVp8lDimensionMismatch,
                   "VP8L width does not match VP8X canvas");
    }
    {
        webp_guard::Policy tight;
        tight.max_dim = 1000u;
        tight.max_pixels = 1000000ULL;
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 2000, 500);
        chunks += make_chunk("VP8 ", vp8_bitstream(2000, 500));
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kVp8xDimensionTooLarge, tight,
                   "canvas width exceeds policy.max_dim");
    }
    {
        webp_guard::Policy tight;
        tight.max_dim = 4096u;
        tight.max_pixels = 1000000ULL;
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 2000, 2000);
        chunks += make_chunk("VP8 ", vp8_bitstream(2000, 2000));
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kVp8xPixelBomb, tight,
                   "canvas pixel count exceeds policy.max_pixels (pixel bomb)");
    }
    {
        Bytes chunks;
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        Bytes xmp;
        xmp.insert(xmp.end(), 4, 0x00u);
        chunks += make_chunk("XMP", xmp);
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kSimpleFormatExtraChunk,
                   "simple format forbids additional chunks");
    }
    {
        Bytes private_payload;
        private_payload.insert(private_payload.end(), 6, 0x99u);
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 4, 4);
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        chunks += make_chunk("prVt", private_payload);
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kUnknownChunk,
                   "unknown private FourCC rejected by strict policy");
    }
    {
        Bytes iccp;
        iccp.insert(iccp.end(), 4, 0x11u);
        Bytes chunks;
        chunks += vp8x_chunk(0x20, 8, 8);
        chunks += make_chunk("ICCP", iccp);
        chunks += make_chunk("ICCP", iccp);
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kDuplicateChunk,
                   "duplicate ICCP single-value chunk");
    }
    {
        Bytes exif;
        exif.insert(exif.end(), 4, 0x22u);
        Bytes chunks;
        chunks += vp8x_chunk(0x08, 8, 8);
        chunks += make_chunk("EXIF", exif);
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kChunkOrder,
                   "EXIF must follow the bitstream chunk");
    }
    {
        Bytes bad_vp8x = vp8x_chunk(0x01, 4, 4);
        bad_vp8x[8] = 0x01;
        Bytes chunks;
        chunks += bad_vp8x;
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kVp8xReservedNonZero,
                   "VP8X reserved bit 0 must be zero");
    }
    {
        Bytes bad_vp8x = vp8x_chunk(0x00, 4, 4);
        bad_vp8x.insert(bad_vp8x.begin() + 18, 2, 0x00u);
        put_u32_at(bad_vp8x, 4, 12);
        expect_err(make_riff(bad_vp8x),
                   webp_guard::ErrorCode::kVp8xBadChunkSize,
                   "VP8X chunk_size must be 10");
    }
    {
        Bytes bad_anim = anim_chunk();
        put_u32_at(bad_anim, 4, 4);
        Bytes frame;
        frame += make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes chunks;
        chunks += vp8x_chunk(0x02, 4, 4);
        chunks += bad_anim;
        chunks += anmf_chunk(0, 0, 4, 4, frame);
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kAnimBadChunkSize,
                   "ANIM chunk_size must be 6");
    }
    {
        Bytes frame;
        frame += make_chunk("VP8 ", vp8_bitstream(8, 8));
        Bytes bad_anmf = anmf_chunk(0, 0, 4, 4, frame);
        put_u32_at(bad_anmf, 4, 8);
        Bytes chunks;
        chunks += vp8x_chunk(0x02, 4, 4);
        chunks += anim_chunk();
        chunks += bad_anmf;
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kAnmfTruncated,
                   "ANMF payload smaller than 16-byte frame header");
    }
    {
        Bytes frame;
        frame += alph_chunk(0x00, 15u);
        frame += make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes chunks;
        chunks += vp8x_chunk(0x02 | 0x10, 4, 4);
        chunks += anim_chunk();
        chunks += anmf_chunk(0, 0, 4, 4, frame);
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kAlphBadLength,
                   "uncompressed ANMF ALPH length must equal frame W*H");
    }
    {
        Bytes frame;
        frame += alph_chunk(0x02, 16u);
        frame += make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes chunks;
        chunks += vp8x_chunk(0x02 | 0x10, 4, 4);
        chunks += anim_chunk();
        chunks += anmf_chunk(0, 0, 4, 4, frame);
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kAlphBadCompression,
                   "ALPH compression method 2/3 is forbidden");
    }
    {
        Bytes frame;
        frame += alph_chunk(0xC0, 16u);
        frame += make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes chunks;
        chunks += vp8x_chunk(0x02 | 0x10, 4, 4);
        chunks += anim_chunk();
        chunks += anmf_chunk(0, 0, 4, 4, frame);
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kAlphReservedNonZero,
                   "ALPH reserved high bits must be zero");
    }
    {
        Bytes frame;
        frame += make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes private_sub;
        private_sub.insert(private_sub.end(), 4, 0x55u);
        frame += make_chunk("prVt", private_sub);
        Bytes chunks;
        chunks += vp8x_chunk(0x02, 4, 4);
        chunks += anim_chunk();
        chunks += anmf_chunk(0, 0, 4, 4, frame);
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kAnmfBadSubchunk,
                   "ANMF rejects unknown nested sub-chunk");
    }
    {
        Bytes frame;
        frame += make_chunk("VP8 ", vp8_bitstream(4, 4));
        frame += make_chunk("VP8L", vp8l_bitstream(4, 4));
        Bytes chunks;
        chunks += vp8x_chunk(0x02, 4, 4);
        chunks += anim_chunk();
        chunks += anmf_chunk(0, 0, 4, 4, frame);
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kAnmfBadSubchunk,
                   "ANMF allows only one bitstream chunk");
    }
    {
        Bytes bad_vp8 = vp8_bitstream(4, 4);
        bad_vp8[0] = 0x09;
        expect_err(make_riff(make_chunk("VP8 ", bad_vp8)),
                   webp_guard::ErrorCode::kVp8NotKeyFrame,
                   "VP8 frame_type must be keyframe");
    }
    {
        Bytes bad_vp8 = vp8_bitstream(4, 4);
        bad_vp8[2] = 0x00;
        expect_err(make_riff(make_chunk("VP8 ", bad_vp8)),
                   webp_guard::ErrorCode::kVp8ShowFrameHidden,
                   "VP8 show_frame must be 1");
    }
    {
        Bytes bad_vp8 = vp8_bitstream(4, 4);
        bad_vp8[5] = 0x2B;
        expect_err(make_riff(make_chunk("VP8 ", bad_vp8)),
                   webp_guard::ErrorCode::kVp8BadSyncCode,
                   "VP8 sync code must be 9D 01 2A");
    }
    {
        Bytes truncated;
        truncated.insert(truncated.end(), 6, 0x00u);
        expect_err(make_riff(make_chunk("VP8 ", truncated)),
                   webp_guard::ErrorCode::kVp8Truncated,
                   "VP8 keyframe header truncated");
    }
    {
        Bytes bad_vp8l = vp8l_bitstream(4, 4);
        bad_vp8l[0] = 0x3F;
        expect_err(make_riff(make_chunk("VP8L", bad_vp8l)),
                   webp_guard::ErrorCode::kVp8lBadSignature,
                   "VP8L signature must be 0x2F");
    }
    {
        Bytes bad_vp8l = vp8l_bitstream(4, 4, false, 1);
        expect_err(make_riff(make_chunk("VP8L", bad_vp8l)),
                   webp_guard::ErrorCode::kVp8lBadVersion,
                   "VP8L version_number must be 0");
    }
    {
        Bytes truncated_vp8l;
        truncated_vp8l.insert(truncated_vp8l.end(), 3, 0x00u);
        expect_err(make_riff(make_chunk("VP8L", truncated_vp8l)),
                   webp_guard::ErrorCode::kVp8lTruncated,
                   "VP8L header truncated");
    }
    {
        Bytes file = make_riff(vp8x_chunk(0x00, 4, 4));
        expect_err(file, webp_guard::ErrorCode::kMissingBitstream,
                   "VP8X file without bitstream chunk");
    }
    {
        Bytes tiny;
        tiny.insert(tiny.end(), 8, 0x00u);
        expect_err(tiny, webp_guard::ErrorCode::kTooSmall,
                   "file smaller than RIFF container header");
    }
    {
        Bytes file = make_riff(make_chunk("VP8 ", vp8_bitstream(4, 4)));
        file[0] = 'X';
        expect_err(file, webp_guard::ErrorCode::kBadRiffFourcc,
                   "RIFF FourCC forged");
    }
    {
        Bytes file = make_riff(make_chunk("VP8 ", vp8_bitstream(4, 4)));
        file[8] = 'X';
        expect_err(file, webp_guard::ErrorCode::kBadWebpFourcc,
                   "WEBP FourCC forged");
    }
    {
        Bytes chunks;
        chunks += make_chunk("JUNK", Bytes{});
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kFirstChunkInvalid,
                   "first chunk must be VP8 /VP8L/VP8X");
    }
    {
        Bytes chunks;
        chunks += vp8x_chunk(0x00, 8, 8);
        chunks += alph_chunk(0x00, 64u);
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kFlagChunkMismatch,
                   "top-level ALPH present while VP8X ALPH flag is clear");
    }
    {
        Bytes chunks;
        chunks += vp8x_chunk(0x10, 8, 8);
        chunks += alph_chunk(0x00, 63u);
        chunks += make_chunk("VP8 ", vp8_bitstream(8, 8));
        expect_err(make_riff(chunks), webp_guard::ErrorCode::kAlphBadLength,
                   "top-level raw ALPH length must equal canvas W*H");
    }
    {
        Bytes bad_vp8x = vp8x_chunk(0x80, 4, 4);
        Bytes chunks;
        chunks += bad_vp8x;
        chunks += make_chunk("VP8 ", vp8_bitstream(4, 4));
        expect_err(make_riff(chunks),
                   webp_guard::ErrorCode::kVp8xReservedNonZero,
                   "VP8X reserved bit 7 must be zero");
    }
    {
        Bytes file = make_riff(make_chunk("VP8L", vp8l_bitstream(4, 4)));
        const size_t size_field = find_chunk_size_offset(file, "VP8L");
        put_u32_at(file, size_field,
                   static_cast<uint32_t>(file.size() - size_field));
        expect_err(file, webp_guard::ErrorCode::kChunkOutOfBounds,
                   "chunk_size reaching past EOF rejected without wrap");
    }
    {
        Bytes chunks = make_chunk("VP8 ", vp8_bitstream(4, 4));
        Bytes file = make_riff(chunks);
        const size_t cut = file.size() - 14u;
        put_u32_at(file, 4, static_cast<uint32_t>(cut - 8u));
        file.resize(cut);
        expect_err(file, webp_guard::ErrorCode::kTruncatedChunkHeader,
                   "truncated trailing chunk header rejected");
    }
}

}  // namespace

int main() {
    run_valid_cases();
    run_attack_cases();
    if (g_failures != 0) {
        std::printf("%d / %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("all %d checks passed\n", g_checks);
    return 0;
}

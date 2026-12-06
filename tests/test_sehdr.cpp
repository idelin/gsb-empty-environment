#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "mini_test.hpp"
#include "test_fixtures.hpp"
#include "protvirt/sehdr.hpp"

using namespace protvirt;
using namespace pvt_test;

namespace {

struct Env {
    Aes256KeyBytes header_key = test_header_key();
    SehdrHeader header = make_test_header();
    ByteBuffer blob = build_valid_blob(header, header_key);
    ReplayGuard guard;
    SehdrVerifier verifier{header_key, guard};
    VerifyPolicy policy;
};

ByteBuffer mutated(const ByteBuffer& blob, std::size_t offset, uint8_t value) {
    ByteBuffer copy = blob;
    copy[offset] = value;
    return copy;
}

}  // namespace

TEST_CASE("sehdr valid blob verifies and round-trips every field") {
    Env env;
    auto result = env.verifier.verify(ByteSpan(env.blob), env.policy);
    CHECK(result.ok());
    const SehdrHeader& h = result.value();
    CHECK_EQ(h.version, SEHDR_VERSION);
    CHECK_EQ(h.header_len, static_cast<uint32_t>(env.blob.size() - SEHDR_TAG_SIZE));
    CHECK_EQ(h.guest_id, env.header.guest_id);
    CHECK_EQ(h.epoch, 1ULL);
    CHECK_EQ(h.pcf, env.header.pcf);
    CHECK_EQ(h.scf, env.header.scf);
    CHECK_EQ(h.iv, env.header.iv);
    CHECK_EQ(h.page_shift, SEHDR_PAGE_SHIFT);
    CHECK_EQ(h.gpa_base, env.header.gpa_base);
    CHECK_EQ(h.gpa_limit, env.header.gpa_limit);
    CHECK_EQ(h.payload_len, env.header.payload_len);
    CHECK_EQ(h.payload_sha512, env.header.payload_sha512);
    CHECK_EQ(h.slots.size(), 2u);
    CHECK_EQ(h.slots[0].slot_id, 1u);
    CHECK_EQ(h.slots[0].key, env.header.slots[0].key);
    CHECK_EQ(h.slots[1].slot_id, 2u);
    CHECK_EQ(h.slots[1].key, env.header.slots[1].key);
    CHECK_EQ(env.guard.last_epoch(h.guest_id), 1ULL);
}

TEST_CASE("sehdr rejects truncated and bad magic/version blobs") {
    Env env;
    ReplayGuard guard;
    SehdrVerifier verifier(env.header_key, guard);
    VerifyPolicy policy;

    CHECK_EQ(expect_error(verifier.verify(ByteSpan{}, policy), "empty"),
             SehdrError::Truncated);

    ByteBuffer short_blob = env.blob;
    short_blob.resize(SEHDR_FIXED_SIZE + 4);
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(short_blob), policy), "short"),
             SehdrError::Truncated);

    ByteBuffer bad_magic = mutated(env.blob, 0, env.blob[0] ^ 0xFF);
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(bad_magic), policy), "magic"),
             SehdrError::BadMagic);

    ByteBuffer bad_version = env.blob;
    be_store32(bad_version.data() + 8, SEHDR_VERSION + 1);
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(bad_version), policy),
                          "version"),
             SehdrError::UnsupportedVersion);

    ByteBuffer bad_len = env.blob;
    be_store32(bad_len.data() + 12, 0xFFFF0000u);
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(bad_len), policy), "len"),
             SehdrError::BadHeaderLength);

    ByteBuffer cut_tag = env.blob;
    cut_tag.resize(cut_tag.size() - 1);
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(cut_tag), policy),
                          "missing tag byte"),
             SehdrError::BadHeaderLength);

    Aes256KeyBytes wrong_key = deterministic_key(0x99);
    ReplayGuard guard2;
    SehdrVerifier wrong_verifier(wrong_key, guard2);
    CHECK_EQ(expect_error(wrong_verifier.verify(ByteSpan(env.blob), policy),
                          "wrong key"),
             SehdrError::AuthTagMismatch);
}

TEST_CASE("sehdr header tampering breaks the GCM authentication tag") {
    Env env;
    VerifyPolicy policy;

    const std::size_t tag_offset = env.blob.size() - SEHDR_TAG_SIZE;
    const std::size_t tamper_offsets[] = {
        tag_offset,            // tag byte itself
        168,                   // first AES key byte of slot 0 (slot @160 + 8)
        39,                    // low byte of guest_id
        96 + 63,               // last SHA-512 payload digest byte
        48,                    // first IV byte
        88                     // high byte of payload_len (stays page-multiple)
    };
    for (std::size_t offset : tamper_offsets) {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer tampered = mutated(env.blob, offset, env.blob[offset] ^ 0x01);
        SehdrError error = expect_error(
            verifier.verify(ByteSpan(tampered), policy),
            ("tamper offset " + std::to_string(offset)).c_str());
        CHECK_EQ(error, SehdrError::AuthTagMismatch);
    }

    // The untouched blob still verifies with a fresh guard after attacks.
    ReplayGuard guard;
    SehdrVerifier verifier(env.header_key, guard);
    CHECK(verifier.verify(ByteSpan(env.blob), policy).ok());
}

TEST_CASE("sehdr rejects nonzero reserved bits and reserved fields") {
    Env env;
    VerifyPolicy policy;

    auto verify_patched = [&](const char* label, std::size_t offset,
                              uint32_t value) {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer patched = env.blob;
        be_store32(patched.data() + offset, value);
        SehdrError error = expect_error(
            verifier.verify(ByteSpan(patched), policy), label);
        CHECK_EQ(error, SehdrError::ReservedBitsSet);
    };

    verify_patched("pcf reserved bit", 16, env.header.pcf | 0x80000000u);
    verify_patched("scf reserved bit", 20, env.header.scf | 0x00000100u);
    verify_patched("reserved word", 24, 0x00000001u);

    // Slot flag reserved bits.
    {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer patched = env.blob;
        be_store32(patched.data() + 160 + 4, 0x0000FFFFu);
        CHECK_EQ(expect_error(verifier.verify(ByteSpan(patched), policy),
                              "slot flags"),
                 SehdrError::BadSlotFlag);
    }
    // Slot reserved zero region (slot 0 reserved bytes start at 160 + 40).
    {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer patched = mutated(env.blob, 160 + 40 + 3, 0x01);
        CHECK_EQ(expect_error(verifier.verify(ByteSpan(patched), policy),
                              "slot reserved"),
                 SehdrError::BadSlotFlag);
    }
    // Slot count must match the encoded slot array.
    {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer patched = env.blob;
        be_store32(patched.data() + 28, 3u);
        CHECK_EQ(expect_error(verifier.verify(ByteSpan(patched), policy),
                              "slot count"),
                 SehdrError::BadSlotCount);
    }
}

TEST_CASE("sehdr debug flag requires host authorization") {
    Aes256KeyBytes key = test_header_key();
    SehdrHeader header = make_test_header(0x47534201ULL, 1, true);
    ByteBuffer blob = build_valid_blob(header, key);

    ReplayGuard guard;
    SehdrVerifier verifier(key, guard);
    VerifyPolicy strict;  // debug_authorized = false

    // Unauthorized debug header is rejected...
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(blob), strict),
                          "debug without grant"),
             SehdrError::DebugUnauthorized);
    // ...and the rejected attempt does not consume the replay epoch.
    VerifyPolicy granted;
    granted.debug_authorized = true;
    auto ok = verifier.verify(ByteSpan(blob), granted);
    CHECK(ok.ok());
    CHECK_EQ(ok.value().pcf & PCF_DEBUG, PCF_DEBUG);

    // Re-presenting the same debug header is now a replay.
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(blob), granted),
                          "debug replay"),
             SehdrError::HeaderReplayed);
}

TEST_CASE("sehdr replay guard blocks duplicate and stale epochs") {
    Aes256KeyBytes key = test_header_key();
    SehdrHeader h1 = make_test_header(0x11111111ULL, 1);
    ByteBuffer b1 = build_valid_blob(h1, key);
    SehdrHeader h2 = make_test_header(0x11111111ULL, 2);
    ByteBuffer b2 = build_valid_blob(h2, key);
    SehdrHeader h_old = make_test_header(0x11111111ULL, 1);
    ByteBuffer b_old = build_valid_blob(h_old, key);
    SehdrHeader h_other_guest = make_test_header(0x22222222ULL, 1);
    ByteBuffer b_other = build_valid_blob(h_other_guest, key);

    ReplayGuard guard;
    SehdrVerifier verifier(key, guard);
    VerifyPolicy policy;

    CHECK(verifier.verify(ByteSpan(b1), policy).ok());
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(b1), policy),
                          "exact replay"),
             SehdrError::HeaderReplayed);
    CHECK(verifier.verify(ByteSpan(b2), policy).ok());
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(b_old), policy),
                          "old epoch rollback"),
             SehdrError::StaleEpoch);
    // Epoch tracking is per guest identity.
    CHECK(verifier.verify(ByteSpan(b_other), policy).ok());
}

TEST_CASE("sehdr enforces 64-bit GPA alignment and address bounds") {
    Env env;
    VerifyPolicy policy;

    {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer misaligned_base = env.blob;
        misaligned_base[71] = 0x01;  // low byte of gpa_base
        CHECK_EQ(expect_error(verifier.verify(ByteSpan(misaligned_base), policy),
                              "misaligned base"),
                 SehdrError::AddressAlignment);
    }
    {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer misaligned_limit = env.blob;
        misaligned_limit[79] = 0x02;  // low byte of gpa_limit
        CHECK_EQ(expect_error(verifier.verify(ByteSpan(misaligned_limit), policy),
                              "misaligned limit"),
                 SehdrError::AddressAlignment);
    }
    {
        ReplayGuard guard;
        SehdrVerifier verifier(env.header_key, guard);
        ByteBuffer inverted = env.blob;
        be_store64(inverted.data() + 72, 0x1000ULL);  // below gpa_base
        CHECK_EQ(expect_error(verifier.verify(ByteSpan(inverted), policy),
                              "inverted window"),
                 SehdrError::AddressBounds);
    }

    SehdrBuildParams bad_align;
    bad_align.gpa_base = 0x1234ULL;
    bad_align.gpa_limit = 0x200000ULL;
    bad_align.slots = env.header.slots;
    CHECK_EQ(expect_error(build_sehdr(bad_align, env.header_key),
                         "builder alignment"),
             SehdrError::AddressAlignment);

    SehdrBuildParams bad_window;
    bad_window.gpa_base = 0x10000000ULL;
    bad_window.gpa_limit = 0x10000000ULL;
    bad_window.slots = env.header.slots;
    CHECK_EQ(expect_error(build_sehdr(bad_window, env.header_key),
                         "builder bounds"),
             SehdrError::AddressBounds);
}

TEST_CASE("sehdr sha512 payload digest is verified and tamper-sensitive") {
    Env env;
    std::vector<uint8_t> payload(env.header.payload_len);
    for (std::size_t i = 0; i < payload.size(); ++i)
        payload[i] = static_cast<uint8_t>((i * 29 + 3) % 256);
    env.blob = build_valid_blob(env.header, env.header_key, payload);

    ReplayGuard guard;
    SehdrVerifier verifier(env.header_key, guard);
    auto result = verifier.verify(ByteSpan(env.blob), VerifyPolicy{});
    CHECK(result.ok());
    const SehdrHeader& parsed = result.value();
    CHECK(SehdrVerifier::verify_payload_digest(parsed, ByteSpan(payload)).ok());

    std::vector<uint8_t> tampered = payload;
    tampered[payload.size() / 2] ^= 0x01;
    CHECK_EQ(SehdrVerifier::verify_payload_digest(parsed, ByteSpan(tampered))
                 .error(),
             SehdrError::PayloadDigestMismatch);

    std::vector<uint8_t> other(payload.size(), 0x00);
    CHECK_EQ(SehdrVerifier::verify_payload_digest(parsed, ByteSpan(other))
                 .error(),
             SehdrError::PayloadDigestMismatch);
}

TEST_CASE("sehdr builder rejects duplicate slot ids and bad payload length") {
    Env env;
    SehdrBuildParams params;
    params.slots = env.header.slots;
    params.slots[1].slot_id = params.slots[0].slot_id;
    CHECK_EQ(expect_error(build_sehdr(params, env.header_key), "dup slots"),
             SehdrError::DuplicateSlotId);

    SehdrBuildParams bad_payload;
    bad_payload.slots = env.header.slots;
    bad_payload.payload_len = 4097;
    CHECK_EQ(expect_error(build_sehdr(bad_payload, env.header_key),
                          "payload len"),
             SehdrError::BadPayloadLength);

    SehdrBuildParams no_slots;
    CHECK_EQ(expect_error(build_sehdr(no_slots, env.header_key), "no slots"),
             SehdrError::BadSlotCount);
}

#include <array>
#include <cstdint>
#include <cstring>

#include "mini_test.hpp"
#include "test_fixtures.hpp"
#include "protvirt/page_arbiter.hpp"

using namespace protvirt;
using namespace pvt_test;

namespace {

struct ArbEnv {
    SehdrHeader header = make_test_header();
    PageArbiter arb{header, 16};
    const uint64_t base = header.gpa_base;
    uint64_t gpa(uint32_t frame_index) const {
        return header.gpa_base + static_cast<uint64_t>(frame_index) *
                                     SEHDR_PAGE_SIZE;
    }

    // Seals + imports a fresh page and returns the plaintext pattern. The
    // SealedPage is kept in `sealed` (caller owns it for request lifetime).
    std::array<uint8_t, SEHDR_PAGE_SIZE> import(
        uint32_t hpfn, uint32_t gpa_index, uint64_t generation,
        uint8_t seed, SealedPage& sealed, uint32_t slot_id = 1) {
        auto plain = page_pattern(seed);
        sealed = seal_test_page(header, hpfn, gpa(gpa_index), generation,
                                ByteSpan(plain.data(), plain.size()), slot_id);
        PageImportRequest request = make_import_request(
            header, hpfn, gpa(gpa_index), generation, sealed, slot_id);
        expect_status_ok(arb.import_page(request), "import page");
        return plain;
    }
};

}  // namespace

TEST_CASE("arbiter fresh frames start in host state and host can use them") {
    ArbEnv env;
    CHECK_EQ(env.arb.state_of(0), FrameState::Host);
    CHECK_EQ(env.arb.state_of(15), FrameState::Host);

    std::array<uint8_t, SEHDR_PAGE_SIZE> zeros{};
    std::array<uint8_t, SEHDR_PAGE_SIZE> out{};
    CHECK(env.arb.host_read(3, MutableByteSpan(out)).ok());
    CHECK_EQ(out, zeros);

    auto pattern = page_pattern(0x33);
    CHECK(env.arb.host_write(3, ByteSpan(pattern.data(), pattern.size())).ok());
    CHECK(env.arb.host_read(3, MutableByteSpan(out)).ok());
    CHECK_EQ(out, pattern);
    CHECK_EQ(env.arb.state_of(3), FrameState::Host);
}

TEST_CASE("import lands a page in secure state with binding verified") {
    ArbEnv env;
    SealedPage sealed;
    auto plain = env.import(0, 0, 1, 0x10, sealed);

    CHECK_EQ(env.arb.state_of(0), FrameState::Secure);
    std::array<uint8_t, SEHDR_PAGE_SIZE> out{};
    CHECK(env.arb.guest_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, plain);

    // Host side cannot read or write a non-shared secure page.
    CHECK_EQ(expect_status_error(env.arb.host_read(0, MutableByteSpan(out)),
                                 "host read secure"),
             PageError::HostAccessDenied);
    CHECK_EQ(expect_status_error(
                 env.arb.host_write(0, ByteSpan(plain.data(), plain.size())),
                 "host write secure"),
             PageError::HostAccessDenied);
}

TEST_CASE("explicit share opens host access; unshare closes it again") {
    ArbEnv env;
    SealedPage sealed;
    auto plain = env.import(0, 0, 1, 0x21, sealed);
    std::array<uint8_t, SEHDR_PAGE_SIZE> out{};

    // Sharing is an explicit controlled transition Secure -> Shared.
    expect_status_ok(env.arb.share_page(0), "share");
    CHECK_EQ(env.arb.state_of(0), FrameState::Shared);
    CHECK(env.arb.host_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, plain);

    // Host writes into the shared window are visible to the guest.
    auto host_data = page_pattern(0x77);
    CHECK(env.arb.host_write(0, ByteSpan(host_data.data(), host_data.size())).ok());
    CHECK(env.arb.guest_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, host_data);

    // Unshare returns the page to the secure state and revokes host access.
    expect_status_ok(env.arb.unshare_page(0), "unshare");
    CHECK_EQ(env.arb.state_of(0), FrameState::Secure);
    CHECK_EQ(expect_status_error(env.arb.host_read(0, MutableByteSpan(out)),
                                 "host read after unshare"),
             PageError::HostAccessDenied);
    CHECK(env.arb.guest_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, host_data);
}

TEST_CASE("state machine rejects unauthorized transitions") {
    ArbEnv env;
    SealedPage sealed;
    env.import(0, 0, 1, 0x40, sealed);  // hpfn0 Secure
    expect_status_ok(env.arb.share_page(0), "share first");  // Shared

    // Strict transition table.
    CHECK_EQ(expect_status_error(env.arb.share_page(0), "share twice"),
             PageError::InvalidTransition);
    CHECK_EQ(expect_status_error(env.arb.unshare_page(1), "unshare host frame"),
             PageError::InvalidTransition);
    CHECK_EQ(expect_error(env.arb.swap_out(1), "swap out host frame"),
             PageError::InvalidTransition);
    CHECK_EQ(expect_error(env.arb.swap_out(0), "swap out shared page"),
             PageError::InvalidTransition);
    CHECK_EQ(expect_status_error(env.arb.share_page(1), "share host frame"),
             PageError::InvalidTransition);

    expect_status_ok(env.arb.unshare_page(0), "back to secure");
    CHECK_EQ(expect_status_error(env.arb.unshare_page(0), "unshare secure"),
             PageError::InvalidTransition);

    auto swapped = expect_ok(env.arb.swap_out(0), "swap out secure");
    CHECK_EQ(env.arb.state_of(0), FrameState::Swapped);
    CHECK_EQ(expect_error(env.arb.swap_out(0), "swap out twice"),
             PageError::InvalidTransition);
    CHECK_EQ(expect_status_error(env.arb.share_page(0), "share swapped"),
             PageError::InvalidTransition);
    std::array<uint8_t, SEHDR_PAGE_SIZE> scratch{};
    CHECK_EQ(expect_status_error(
                 env.arb.guest_read(0, MutableByteSpan(scratch)),
                 "guest read swapped"),
             PageError::FrameNotResident);

    // Unknown frame numbers.
    CHECK_EQ(expect_status_error(env.arb.share_page(999), "share bad hpfn"),
             PageError::UnknownFrame);
    CHECK_EQ(expect_status_error(env.arb.host_read(999, MutableByteSpan(scratch)),
                                 "read bad hpfn"),
             PageError::UnknownFrame);
}

TEST_CASE("double import and guest address alias are blocked") {
    ArbEnv env;
    SealedPage s0;
    env.import(0, 0, 1, 0x50, s0);

    // Same host frame imported twice.
    PageImportRequest again = make_import_request(env.header, 0, env.gpa(0), 2,
                                                  s0);
    CHECK_EQ(expect_status_error(env.arb.import_page(again), "double import hpfn"),
             PageError::FrameAlreadyBound);

    // Same guest GPA backed by a different host frame: alias conflict.
    SealedPage s_alias;
    auto alias_plain = page_pattern(0x51);
    s_alias = seal_test_page(env.header, 1, env.gpa(0), 1,
                             ByteSpan(alias_plain.data(), alias_plain.size()));
    PageImportRequest alias_req = make_import_request(env.header, 1, env.gpa(0),
                                                      1, s_alias);
    CHECK_EQ(expect_status_error(env.arb.import_page(alias_req), "gpa alias"),
             PageError::GuestAddressAlias);

    // A distinct GPA on a distinct frame imports fine.
    SealedPage s1;
    env.import(1, 1, 1, 0x52, s1);
    CHECK_EQ(env.arb.state_of(1), FrameState::Secure);

    // Teardown releases the alias and allows rebinding.
    expect_status_ok(env.arb.release_frame(0), "release hpfn0");
    CHECK_EQ(env.arb.state_of(0), FrameState::Host);
    SealedPage s_rebind;
    env.import(0, 0, 1, 0x53, s_rebind);
    CHECK_EQ(env.arb.state_of(0), FrameState::Secure);
    // Release hpfn1 (which backs gpa1); replaying the old gpa0->hpfn1
    // record still collides with the rebound gpa0->hpfn0 alias.
    expect_status_ok(env.arb.release_frame(1), "release hpfn1");
    PageImportRequest old_alias = alias_req;
    CHECK_EQ(expect_status_error(env.arb.import_page(old_alias), "alias after release"),
             PageError::GuestAddressAlias);
}

TEST_CASE("cross-page replacement fails tag and address binding") {
    ArbEnv env;

    // A page sealed for (hpfn=0, gpa index 0).
    auto plain_a = page_pattern(0x60);
    SealedPage sealed_a = seal_test_page(
        env.header, 0, env.gpa(0), 1,
        ByteSpan(plain_a.data(), plain_a.size()));

    // Attack 1: submit A's ciphertext against a fresh frame but claim a
    // different guest address (cross-page substitution).
    PageImportRequest wrong_gpa = make_import_request(env.header, 2, env.gpa(2),
                                                      1, sealed_a);
    CHECK_EQ(expect_status_error(env.arb.import_page(wrong_gpa), "cross gpa"),
             PageError::TagMismatch);
    CHECK_EQ(env.arb.state_of(2), FrameState::Host);  // no state change

    // Attack 2: same GPA but a different host frame number in the binding.
    PageImportRequest wrong_hpfn = make_import_request(env.header, 3, env.gpa(0),
                                                       1, sealed_a);
    CHECK_EQ(expect_status_error(env.arb.import_page(wrong_hpfn), "cross hpfn"),
             PageError::TagMismatch);

    // Attack 3: swap ciphertext between two legitimately sealed pages.
    auto plain_b = page_pattern(0x61);
    SealedPage sealed_b = seal_test_page(
        env.header, 1, env.gpa(1), 1,
        ByteSpan(plain_b.data(), plain_b.size()));
    PageImportRequest req_a = make_import_request(env.header, 0, env.gpa(0), 1,
                                                  sealed_b);  // B material at A binding
    CHECK_EQ(expect_status_error(env.arb.import_page(req_a), "swapped ciphertext"),
             PageError::TagMismatch);

    // Legitimate imports still succeed after all attacks.
    PageImportRequest good_a = make_import_request(env.header, 0, env.gpa(0), 1,
                                                   sealed_a);
    PageImportRequest good_b = make_import_request(env.header, 1, env.gpa(1), 1,
                                                   sealed_b);
    expect_status_ok(env.arb.import_page(good_a), "good A");
    expect_status_ok(env.arb.import_page(good_b), "good B");
    std::array<uint8_t, 4096> out{};
    CHECK(env.arb.guest_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, plain_a);
    CHECK(env.arb.guest_read(1, MutableByteSpan(out)).ok());
    CHECK_EQ(out, plain_b);
}

TEST_CASE("import validates guest id, slot, alignment and bounds") {
    ArbEnv env;
    auto plain = page_pattern(0x70);
    SealedPage sealed = seal_test_page(
        env.header, 0, env.gpa(0), 1,
        ByteSpan(plain.data(), plain.size()));

    PageImportRequest bad_guest = make_import_request(env.header, 0, env.gpa(0),
                                                      1, sealed);
    bad_guest.guest_id = env.header.guest_id + 1;
    CHECK_EQ(expect_status_error(env.arb.import_page(bad_guest), "guest mismatch"),
             PageError::GuestMismatch);

    PageImportRequest bad_slot = make_import_request(env.header, 0, env.gpa(0),
                                                     1, sealed, 99);
    // The tag was produced with slot 1 key; slot 99 is unknown anyway.
    CHECK_EQ(expect_status_error(env.arb.import_page(bad_slot), "unknown slot"),
             PageError::UnknownKeySlot);

    PageImportRequest zero_gen = make_import_request(env.header, 0, env.gpa(0), 0,
                                                     sealed);
    CHECK_EQ(expect_status_error(env.arb.import_page(zero_gen), "zero gen"),
             PageError::GenerationZero);

    PageImportRequest misaligned = make_import_request(env.header, 0,
                                                      env.gpa(0) + 1, 1, sealed);
    CHECK_EQ(expect_status_error(env.arb.import_page(misaligned), "alignment"),
             PageError::Alignment);

    PageImportRequest out_of_window = make_import_request(
        env.header, 0, env.header.gpa_limit, 1, sealed);
    CHECK_EQ(expect_status_error(env.arb.import_page(out_of_window), "bounds"),
             PageError::AddressBounds);

    PageImportRequest bad_frame = make_import_request(env.header, 999, env.gpa(0),
                                                     1, sealed);
    CHECK_EQ(expect_status_error(env.arb.import_page(bad_frame), "bad frame"),
             PageError::UnknownFrame);

    // Wrong payload size.
    PageImportRequest short_ct = make_import_request(env.header, 0, env.gpa(0), 1,
                                                     sealed);
    short_ct.ciphertext = ByteSpan(sealed.ciphertext.data(), 123);
    CHECK_EQ(expect_status_error(env.arb.import_page(short_ct), "short ct"),
             PageError::PayloadSize);
}

TEST_CASE("swap out / swap in round trip preserves plaintext") {
    ArbEnv env;
    SealedPage sealed;
    auto plain = env.import(0, 0, 1, 0x80, sealed);

    SwapRecord record = expect_ok(env.arb.swap_out(0), "swap out");
    CHECK_EQ(record.generation, 2ULL);  // import gen 1 -> swap seal gen 2
    CHECK_EQ(record.ciphertext.size(), SEHDR_PAGE_SIZE);
    CHECK_EQ(env.arb.state_of(0), FrameState::Swapped);
    CHECK_EQ(env.arb.swap_journal().size(), 1u);

    std::array<uint8_t, SEHDR_PAGE_SIZE> out{};
    CHECK_EQ(expect_status_error(env.arb.guest_read(0, MutableByteSpan(out)),
                                 "guest read swapped"),
             PageError::FrameNotResident);
    CHECK_EQ(expect_status_error(env.arb.host_read(0, MutableByteSpan(out)),
                                 "host read swapped"),
             PageError::FrameNotResident);

    expect_status_ok(env.arb.swap_in(record), "swap in");
    CHECK_EQ(env.arb.state_of(0), FrameState::Secure);
    CHECK(env.arb.guest_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, plain);
}

TEST_CASE("old swapped page rollback replay is intercepted by generation") {
    ArbEnv env;
    SealedPage sealed;
    auto plain_v1 = env.import(0, 0, 1, 0x90, sealed);

    // Cycle 1: swap out generation 2, swap back in.
    SwapRecord r_gen2 = expect_ok(env.arb.swap_out(0), "swap out gen2");
    expect_status_ok(env.arb.swap_in(r_gen2), "swap in gen2");

    // Guest modifies the page (new content) and the next swap seals gen 3.
    auto plain_v2 = page_pattern(0x91);
    CHECK(env.arb.guest_write(0, ByteSpan(plain_v2.data(), plain_v2.size())).ok());
    SwapRecord r_gen3 = expect_ok(env.arb.swap_out(0), "swap out gen3");
    CHECK_EQ(r_gen3.generation, 3ULL);
    CHECK_EQ(env.arb.swap_journal().size(), 2u);

    // Attacker replays the OLD generation-2 swap record while the frame expects
    // generation 3: rollback must be rejected.
    PageError rollback_error = expect_status_error(
        env.arb.swap_in(r_gen2), "replay old swap record");
    CHECK_EQ(rollback_error, PageError::StaleGeneration);
    CHECK_EQ(env.arb.state_of(0), FrameState::Swapped);  // unchanged

    // Replaying a record from a still-older cycle is also rejected.
    SwapRecord r_gen2_copy = env.arb.swap_journal()[0];
    CHECK_EQ(expect_status_error(env.arb.swap_in(r_gen2_copy),
                                "journal old record"),
             PageError::StaleGeneration);

    // The current generation-3 record restores the NEW content.
    expect_status_ok(env.arb.swap_in(r_gen3), "swap in current");
    std::array<uint8_t, SEHDR_PAGE_SIZE> out{};
    CHECK(env.arb.guest_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, plain_v2);
    CHECK_NE(out, plain_v1);

    // Another cycle: replaying the just-consumed gen3 record after a gen4
    // swap-out is a replay and must be blocked.
    SwapRecord r_gen4 = expect_ok(env.arb.swap_out(0), "swap out gen4");
    CHECK_EQ(r_gen4.generation, 4ULL);
    CHECK_EQ(expect_status_error(env.arb.swap_in(r_gen3), "replay consumed record"),
             PageError::StaleGeneration);
    expect_status_ok(env.arb.swap_in(r_gen4), "swap in gen4");
}

TEST_CASE("tampered swap record fails tag verification") {
    ArbEnv env;
    SealedPage sealed;
    env.import(0, 0, 1, 0xa0, sealed);
    SwapRecord record = expect_ok(env.arb.swap_out(0), "swap out");

    SwapRecord tampered_ct = record;
    tampered_ct.ciphertext[100] ^= 0x01;
    CHECK_EQ(expect_status_error(env.arb.swap_in(tampered_ct), "tampered ct"),
             PageError::TagMismatch);
    CHECK_EQ(env.arb.state_of(0), FrameState::Swapped);

    SwapRecord tampered_tag = record;
    tampered_tag.tag[0] ^= 0xFF;
    CHECK_EQ(expect_status_error(env.arb.swap_in(tampered_tag), "tampered tag"),
             PageError::TagMismatch);

    // Binding mismatch: record claims a different GPA.
    SwapRecord wrong_binding = record;
    wrong_binding.gpa = env.gpa(7);
    CHECK_EQ(expect_status_error(env.arb.swap_in(wrong_binding), "wrong gpa"),
             PageError::SwapRecordMismatch);

    // The authentic record still swaps in.
    expect_status_ok(env.arb.swap_in(record), "authentic swap in");
    CHECK_EQ(env.arb.state_of(0), FrameState::Secure);
}

TEST_CASE("swap_in on resident frame and unknown frame are rejected") {
    ArbEnv env;
    SealedPage sealed;
    env.import(0, 0, 1, 0xb0, sealed);
    SwapRecord record = expect_ok(env.arb.swap_out(0), "swap out");
    expect_status_ok(env.arb.swap_in(record), "swap in");

    CHECK_EQ(expect_status_error(env.arb.swap_in(record), "swap in while secure"),
             PageError::InvalidTransition);

    SwapRecord ghost = record;
    ghost.hpfn = 4242;
    CHECK_EQ(expect_status_error(env.arb.swap_in(ghost), "ghost frame"),
             PageError::UnknownFrame);
}

TEST_CASE("multiple slots and pages coexist with independent bindings") {
    ArbEnv env;
    SealedPage s1, s2;
    auto p1 = env.import(0, 0, 1, 0xc1, s1, 1);
    auto p2 = env.import(1, 1, 5, 0xc2, s2, 2);

    CHECK_EQ(env.arb.frame(0).slot_id, 1u);
    CHECK_EQ(env.arb.frame(1).slot_id, 2u);
    CHECK_EQ(env.arb.frame(1).generation, 5ULL);

    std::array<uint8_t, 4096> out{};
    CHECK(env.arb.guest_read(0, MutableByteSpan(out)).ok());
    CHECK_EQ(out, p1);
    CHECK(env.arb.guest_read(1, MutableByteSpan(out)).ok());
    CHECK_EQ(out, p2);

    // Swapping page 1 does not affect page 0.
    SwapRecord r2 = expect_ok(env.arb.swap_out(1), "swap page1");
    CHECK_EQ(env.arb.state_of(1), FrameState::Swapped);
    CHECK_EQ(env.arb.state_of(0), FrameState::Secure);
    expect_status_ok(env.arb.swap_in(r2), "restore page1");
    CHECK(env.arb.guest_read(1, MutableByteSpan(out)).ok());
    CHECK_EQ(out, p2);
}

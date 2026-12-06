#include <array>
#include <cstdint>
#include <vector>

#include "mini_test.hpp"
#include "test_fixtures.hpp"
#include "protvirt/page_arbiter.hpp"
#include "protvirt/sehdr.hpp"

using namespace protvirt;
using namespace pvt_test;

TEST_CASE("end-to-end SEHDR image validation and guest page arbitration") {
    const Aes256KeyBytes header_key = test_header_key();
    SehdrHeader header = make_test_header();
    constexpr std::size_t PAGE_COUNT = 4;

    std::array<std::array<uint8_t, SEHDR_PAGE_SIZE>, PAGE_COUNT> plains{};
    std::vector<SealedPage> sealed(PAGE_COUNT);
    ByteBuffer payload;
    payload.reserve(PAGE_COUNT * SEHDR_PAGE_SIZE);

    for (std::size_t i = 0; i < PAGE_COUNT; ++i) {
        plains[i] = page_pattern(static_cast<uint8_t>(0xd0 + i));
        const uint64_t gpa = header.gpa_base + i * SEHDR_PAGE_SIZE;
        sealed[i] = seal_test_page(
            header, static_cast<uint32_t>(i), gpa, 1,
            ByteSpan(plains[i].data(), plains[i].size()), 1);
        CHECK_EQ(sealed[i].ciphertext.size(), SEHDR_PAGE_SIZE);
        payload.insert(payload.end(), sealed[i].ciphertext.begin(),
                       sealed[i].ciphertext.end());
    }
    CHECK_EQ(payload.size(), PAGE_COUNT * SEHDR_PAGE_SIZE);

    // Build the SEHDR carrying the SHA-512 of the ciphertext payload.
    ByteBuffer blob = build_valid_blob(header, header_key, payload);

    // Host boot: verify header tag, flags, alignment and replay state.
    ReplayGuard guard;
    SehdrVerifier verifier(header_key, guard);
    VerifyPolicy policy;
    auto verified = verifier.verify(ByteSpan(blob), policy);
    CHECK(verified.ok());
    const SehdrHeader& parsed = verified.value();

    // Payload integrity.
    CHECK(SehdrVerifier::verify_payload_digest(parsed, ByteSpan(payload)).ok());

    // The arbitration host consumes the verified header.
    PageArbiter arb(parsed, 8);
    for (std::size_t i = 0; i < PAGE_COUNT; ++i) {
        const uint64_t gpa = parsed.gpa_base + i * SEHDR_PAGE_SIZE;
        PageImportRequest request = make_import_request(
            parsed, static_cast<uint32_t>(i), gpa, 1, sealed[i], 1);
        expect_status_ok(arb.import_page(request), "e2e import");
        std::array<uint8_t, SEHDR_PAGE_SIZE> out{};
        CHECK(arb.guest_read(static_cast<uint32_t>(i),
                             MutableByteSpan(out)).ok());
        CHECK_EQ(out, plains[i]);
        CHECK_EQ(arb.state_of(static_cast<uint32_t>(i)), FrameState::Secure);
    }

    // Host cannot touch any secure page before explicit sharing.
    std::array<uint8_t, SEHDR_PAGE_SIZE> scratch{};
    CHECK_EQ(expect_status_error(arb.host_read(0, MutableByteSpan(scratch)),
                                 "e2e host gate"),
             PageError::HostAccessDenied);

    // Evict page 2 to ciphertext swap storage, then rollback-attack with the
    // stale record after a guest update cycle.
    SwapRecord r1 = expect_ok(arb.swap_out(2), "e2e swap out");
    expect_status_ok(arb.swap_in(r1), "e2e swap in");
    auto updated = page_pattern(0xef);
    CHECK(arb.guest_write(2, ByteSpan(updated.data(), updated.size())).ok());
    SwapRecord r2 = expect_ok(arb.swap_out(2), "e2e swap out newer");
    CHECK_EQ(expect_status_error(arb.swap_in(r1), "e2e rollback blocked"),
             PageError::StaleGeneration);
    expect_status_ok(arb.swap_in(r2), "e2e current swap in");
    CHECK(arb.guest_read(2, MutableByteSpan(scratch)).ok());
    CHECK_EQ(scratch, updated);

    // Replaying the whole SEHDR is rejected by the persistent replay guard.
    CHECK_EQ(expect_error(verifier.verify(ByteSpan(blob), policy),
                          "e2e header replay"),
             SehdrError::HeaderReplayed);
}

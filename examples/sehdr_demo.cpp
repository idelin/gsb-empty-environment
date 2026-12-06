// Minimal embeddable usage walkthrough for the ProtVirt SEHDR arbitration
// library. Build with the project CMake target `protvirt_demo`.
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "protvirt/page_arbiter.hpp"
#include "protvirt/sehdr.hpp"

using namespace protvirt;

namespace {

int failures = 0;

void check(bool condition, const char* label) {
    std::printf("  [%s] %s\n", condition ? "ok" : "FAIL", label);
    if (!condition) ++failures;
}

std::array<uint8_t, 32> make_key(uint8_t seed) {
    std::array<uint8_t, 32> key{};
    for (std::size_t i = 0; i < key.size(); ++i)
        key[i] = static_cast<uint8_t>((i * 37 + seed * 13 + 7) & 0xFF);
    return key;
}

}  // namespace

int main() {
    std::printf("== ProtVirt SEHDR + page arbiter demo ==\n");

    // 1. Provision the header authentication key and one 256-bit page key slot.
    const Aes256KeyBytes header_key = make_key(0x7e);
    KeySlot page_slot;
    page_slot.slot_id = 1;
    page_slot.flags = KEY_SLOT_FLAG_ACTIVE;
    page_slot.key = make_key(0x01);

    const uint64_t gpa_base = 0x10000000ULL;
    const uint64_t gpa = gpa_base;  // first 4 KiB guest frame

    // 2. Simulate the guest sealing one 4 KiB page and the SEHDR payload.
    std::array<uint8_t, SEHDR_PAGE_SIZE> guest_page{};
    for (std::size_t i = 0; i < guest_page.size(); ++i)
        guest_page[i] = static_cast<uint8_t>(i % 251);
    const std::array<uint8_t, GCM_IV_SIZE> iv =
        [] { std::array<uint8_t, GCM_IV_SIZE> v{}; for (int i = 0; i < 12; ++i) v[i] = static_cast<uint8_t>(i + 1); return v; }();

    SehdrHeader header_template;
    header_template.pcf = PCF_SECURE_BOOT | PCF_SHARED_IO;
    header_template.scf = SCF_FORCE_ENCRYPT | SCF_ROLLBACK_GUARD;
    header_template.guest_id = 0x47534201ULL;
    header_template.epoch = 1;
    header_template.iv = iv;
    header_template.gpa_base = gpa_base;
    header_template.gpa_limit = gpa_base + 16 * SEHDR_PAGE_SIZE;
    header_template.payload_len = SEHDR_PAGE_SIZE;
    header_template.slots.push_back(page_slot);

    SealedPage sealed = seal_guest_page(header_template, page_slot, /*hpfn=*/0,
                                        gpa, /*generation=*/1,
                                        ByteSpan(guest_page.data(),
                                                 guest_page.size()));
    ByteBuffer payload = sealed.ciphertext;
    header_template.payload_sha512 = sehdr_payload_digest(ByteSpan(payload));

    SehdrBuildParams params;
    params.pcf = header_template.pcf;
    params.scf = header_template.scf;
    params.guest_id = header_template.guest_id;
    params.epoch = header_template.epoch;
    params.iv = iv;
    params.gpa_base = gpa_base;
    params.gpa_limit = header_template.gpa_limit;
    params.payload_len = header_template.payload_len;
    params.payload_sha512 = header_template.payload_sha512;
    params.slots.push_back(page_slot);
    ByteBuffer sehdr_blob = build_sehdr(params, header_key).take_value();
    std::printf("  built SEHDR blob: %zu bytes (header tag %s)\n",
                sehdr_blob.size(),
                to_hex(ByteSpan(sehdr_blob.data() + sehdr_blob.size() - 16, 16))
                    .c_str());

    // 3. Host boot verifies the header with a persistent replay guard.
    ReplayGuard replay;
    SehdrVerifier verifier(header_key, replay);
    auto verified = verifier.verify(ByteSpan(sehdr_blob), VerifyPolicy{});
    check(verified.ok(), "SEHDR GCM tag + flags + alignment + epoch valid");
    if (!verified.ok()) {
        std::printf("    error: %s\n", sehdr_error_message(verified.error()));
        return 1;
    }
    const SehdrHeader& header = verified.value();
    check(SehdrVerifier::verify_payload_digest(header, ByteSpan(payload)).ok(),
          "payload SHA-512 digest matches");

    // 4. Arbiter imports the page; host access to the secure page is denied.
    PageArbiter arbiter(header, /*host_frame_count=*/8);
    PageImportRequest request;
    request.hpfn = 0;
    request.guest_id = header.guest_id;
    request.gpa = gpa;
    request.generation = 1;
    request.slot_id = 1;
    request.ciphertext = ByteSpan(sealed.ciphertext);
    request.tag = &sealed.tag;
    check(arbiter.import_page(request).ok(), "page imported into Secure state");

    std::array<uint8_t, SEHDR_PAGE_SIZE> host_view{};
    check(arbiter.host_read(0, MutableByteSpan(host_view)).error() ==
              PageError::HostAccessDenied,
          "host read on unshared Secure page denied");

    check(arbiter.share_page(0).ok(), "explicit share -> Shared");
    check(arbiter.host_read(0, MutableByteSpan(host_view)).ok(),
          "host read after explicit share allowed");
    check(std::memcmp(host_view.data(), guest_page.data(),
                      SEHDR_PAGE_SIZE) == 0,
          "shared page plaintext matches guest content");

    // 5. Swap out and demonstrate rollback interception.
    check(arbiter.unshare_page(0).ok(), "unshare -> Secure");
    SwapRecord first_swap = arbiter.swap_out(0).take_value();
    check(arbiter.swap_in(first_swap).ok(), "swap-in current record ok");
    auto newer = guest_page;
    newer[0] ^= 0xFF;
    check(arbiter.guest_write(0, ByteSpan(newer.data(), newer.size())).ok(),
          "guest update");
    SwapRecord newer_swap = arbiter.swap_out(0).take_value();
    check(arbiter.swap_in(first_swap).error() == PageError::StaleGeneration,
          "old swap record rollback rejected (StaleGeneration)");
    check(arbiter.swap_in(newer_swap).ok(), "current swap record restored");

    // 6. Header replay is blocked on the second verification.
    check(verifier.verify(ByteSpan(sehdr_blob), VerifyPolicy{}).error() ==
              SehdrError::HeaderReplayed,
          "replayed SEHDR rejected");

    std::printf("\n== demo finished with %d failure(s) ==\n", failures);
    return failures == 0 ? 0 : 1;
}

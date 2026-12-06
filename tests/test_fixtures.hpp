#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "mini_test.hpp"
#include "protvirt/page_arbiter.hpp"
#include "protvirt/sehdr.hpp"

namespace pvt_test {

using namespace protvirt;

template <typename T, typename E>
const T& expect_ok(const Result<T, E>& result, const char* what) {
    if (!result.ok()) {
        minitest::fail(std::string("expected ok for ") + what +
                        ", got error " +
                        std::to_string(static_cast<int>(result.error())));
    }
    return result.value();
}

template <typename E>
void expect_status_ok(const Status<E>& status, const char* what) {
    if (!status.ok()) {
        minitest::fail(std::string("expected status ok for ") + what +
                        ", got error " +
                        std::to_string(static_cast<int>(status.error())));
    }
}

template <typename T, typename E>
E expect_error(const Result<T, E>& result, const char* what) {
    if (result.ok()) {
        minitest::fail(std::string("expected error for ") + what +
                        " but operation succeeded");
    }
    return result.error();
}

template <typename E>
E expect_status_error(const Status<E>& status, const char* what) {
    if (status.ok()) {
        minitest::fail(std::string("expected error for ") + what +
                        " but status was ok");
    }
    return status.error();
}

inline Aes256KeyBytes deterministic_key(uint8_t seed) {
    Aes256KeyBytes key{};
    for (std::size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>((i * 37u + seed * 13u + 7u) & 0xFFu);
    }
    return key;
}

inline std::array<uint8_t, GCM_IV_SIZE> deterministic_iv(uint8_t seed) {
    std::array<uint8_t, GCM_IV_SIZE> iv{};
    for (std::size_t i = 0; i < iv.size(); ++i) {
        iv[i] = static_cast<uint8_t>((i * 13u + seed * 5u + 1u) & 0xFFu);
    }
    return iv;
}

inline std::array<uint8_t, SEHDR_PAGE_SIZE> page_pattern(uint8_t seed) {
    std::array<uint8_t, SEHDR_PAGE_SIZE> page{};
    for (std::size_t i = 0; i < page.size(); ++i) {
        page[i] = static_cast<uint8_t>((static_cast<unsigned>(i) * 31u +
                                        seed * 17u + (i % 7)) &
                                       0xFFu);
    }
    return page;
}

// A validated-style header with two key slots and a 64-frame GPA window.
inline SehdrHeader make_test_header(uint64_t guest_id = 0x47534201ULL,
                                   uint64_t epoch = 1,
                                   bool with_debug = false) {
    SehdrHeader header;
    header.version = SEHDR_VERSION;
    header.pcf = PCF_SECURE_BOOT | PCF_SHARED_IO;
    if (with_debug) header.pcf |= PCF_DEBUG;
    header.scf = SCF_FORCE_ENCRYPT | SCF_ROLLBACK_GUARD;
    header.slot_count = 2;
    header.guest_id = guest_id;
    header.epoch = epoch;
    header.iv = deterministic_iv(0x11);
    header.page_shift = SEHDR_PAGE_SHIFT;
    header.gpa_base = 0x0000000010000000ULL;
    header.gpa_limit = header.gpa_base + 64ULL * SEHDR_PAGE_SIZE;
    header.payload_offset = SEHDR_FIXED_SIZE + 2 * KEY_SLOT_WIRE_SIZE +
                            SEHDR_TAG_SIZE;
    header.payload_len = 4 * SEHDR_PAGE_SIZE;
    header.payload_sha512.fill(0x5a);

    KeySlot slot_one;
    slot_one.slot_id = 1;
    slot_one.flags = KEY_SLOT_FLAG_ACTIVE;
    slot_one.key = deterministic_key(0x01);
    KeySlot slot_two;
    slot_two.slot_id = 2;
    slot_two.flags = KEY_SLOT_FLAG_ACTIVE;
    slot_two.key = deterministic_key(0x02);
    header.slots = {slot_one, slot_two};
    header.header_len =
        SEHDR_FIXED_SIZE + static_cast<uint32_t>(header.slots.size()) *
                                KEY_SLOT_WIRE_SIZE;
    return header;
}

inline Aes256KeyBytes test_header_key() { return deterministic_key(0x7e); }

// Builds a wire blob from a header-like parameter set using the library
// builder, with a known payload digest.
inline ByteBuffer build_valid_blob(const SehdrHeader& header,
                                  const Aes256KeyBytes& header_key,
                                  const std::vector<uint8_t>& payload = {}) {
    SehdrBuildParams params;
    params.pcf = header.pcf;
    params.scf = header.scf;
    params.guest_id = header.guest_id;
    params.epoch = header.epoch;
    params.iv = header.iv;
    params.gpa_base = header.gpa_base;
    params.gpa_limit = header.gpa_limit;
    params.payload_len = header.payload_len;
    params.slots = header.slots;
    if (!payload.empty()) {
        params.payload_sha512 = sehdr_payload_digest(ByteSpan(payload));
    } else {
        params.payload_sha512 = header.payload_sha512;
    }
    Result<ByteBuffer, SehdrError> built = build_sehdr(params, header_key);
    if (!built.ok()) {
        minitest::fail(std::string("build_sehdr failed: ") +
                       sehdr_error_message(built.error()));
    }
    return built.take_value();
}

inline const KeySlot& find_slot(const SehdrHeader& header, uint32_t slot_id) {
    const KeySlot* slot = nullptr;
    for (const KeySlot& candidate : header.slots) {
        if (candidate.slot_id == slot_id) { slot = &candidate; break; }
    }
    if (slot == nullptr) minitest::fail("test fixture: unknown slot id");
    return *slot;
}

// Seals a 4 KiB page; the returned SealedPage must outlive the request built
// from it via make_import_request.
inline SealedPage seal_test_page(const SehdrHeader& header, uint32_t hpfn,
                                 uint64_t gpa, uint64_t generation,
                                 ByteSpan plaintext, uint32_t slot_id = 1) {
    return seal_guest_page(header, find_slot(header, slot_id), hpfn, gpa,
                           generation, plaintext);
}

inline PageImportRequest make_import_request(const SehdrHeader& header,
                                             uint32_t hpfn, uint64_t gpa,
                                             uint64_t generation,
                                             const SealedPage& sealed,
                                             uint32_t slot_id = 1) {
    PageImportRequest request;
    request.hpfn = hpfn;
    request.guest_id = header.guest_id;
    request.gpa = gpa;
    request.generation = generation;
    request.slot_id = slot_id;
    request.ciphertext = ByteSpan(sealed.ciphertext);
    request.tag = &sealed.tag;
    return request;
}

}  // namespace pvt_test

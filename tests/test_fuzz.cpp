// Deterministic robustness/fuzz checks: the auditor must never crash or throw
// on random, truncated or mutated images, even when every length field is
// attacker controlled.

#include "test_framework.hpp"
#include "samples.hpp"

#include "udif_guard/udif_guard.hpp"

#include <cstdint>
#include <vector>

using namespace udif_guard;
using namespace dmgtest;

namespace {

struct Xorshift {
    std::uint32_t state = 0x12345678u;
    std::uint32_t next() {
        std::uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return x;
    }
};

void audit_must_not_crash(const Bytes& image, const AuditOptions& options) {
    AuditReport report = audit_image(image, options);
    // Consume the report so the compiler keeps the call and the result.
    volatile std::size_t findings = report.findings.size();
    (void)findings;
}

}  // namespace

TEST_CASE(fuzz_random_buffers_never_crash) {
    Xorshift rng;
    AuditOptions options;

    const std::size_t sizes[] = {0, 1, 3, 511, 512, 513, 1024, 4096, 8192};
    for (std::size_t size : sizes) {
        Bytes buffer(size);
        for (std::uint8_t& byte : buffer) {
            byte = static_cast<std::uint8_t>(rng.next() & 0xFFu);
        }
        audit_must_not_crash(buffer, options);
    }

    for (int iteration = 0; iteration < 3000; ++iteration) {
        const std::size_t size = rng.next() % 6000;
        Bytes buffer(size);
        const int mode = rng.next() % 3;
        for (std::size_t i = 0; i < size; ++i) {
            if (mode == 0) {
                buffer[i] = static_cast<std::uint8_t>(rng.next() & 0xFFu);
            } else if (mode == 1) {
                buffer[i] = 0xFF;
            } else {
                buffer[i] = 0x00;
            }
        }
        audit_must_not_crash(buffer, options);

        AuditOptions tight;
        tight.max_block_expansion_ratio = 1.0;
        tight.max_total_expansion_ratio = 1.0;
        audit_must_not_crash(buffer, tight);
    }
}

TEST_CASE(fuzz_mutated_valid_images_never_crash) {
    const Bytes seed = build_valid_basic();
    Xorshift rng;

    for (int iteration = 0; iteration < 4000; ++iteration) {
        Bytes mutated = seed;
        const int operations = 1 + static_cast<int>(rng.next() % 6);
        for (int op = 0; op < operations; ++op) {
            const int kind = rng.next() % 4;
            if (mutated.empty()) break;
            const std::size_t pos = rng.next() % mutated.size();
            if (kind == 0) {
                mutated[pos] = static_cast<std::uint8_t>(rng.next() & 0xFFu);
            } else if (kind == 1) {
                mutated[pos] = 0xFF;
            } else if (kind == 2 && mutated.size() > 512) {
                mutated.erase(mutated.begin() +
                              static_cast<std::ptrdiff_t>(pos %
                                                           mutated.size()));
            } else {
                mutated.insert(mutated.begin() +
                                   static_cast<std::ptrdiff_t>(pos),
                               static_cast<std::uint8_t>(rng.next() & 0xFFu));
            }
        }
        audit_must_not_crash(mutated, AuditOptions{});
    }
}

TEST_CASE(fuzz_every_catalog_sample_under_random_corruption) {
    Xorshift rng;
    for (const SampleDef& def : sample_catalog()) {
        std::string name(def.file);
        name.erase(name.size() - 4);
        Bytes image = build_sample(name);
        for (int iteration = 0; iteration < 50; ++iteration) {
            Bytes mutated = image;
            const std::size_t corruptions = 1 + rng.next() % 8;
            for (std::size_t c = 0; c < corruptions; ++c) {
                if (mutated.empty()) break;
                const std::size_t pos = rng.next() % mutated.size();
                mutated[pos] = static_cast<std::uint8_t>(rng.next() & 0xFFu);
            }
            audit_must_not_crash(mutated, AuditOptions{});
        }
    }
}

TEST_CASE(fuzz_extreme_length_fields_are_bounded) {
    // Hand-crafted trailers claiming absurd ranges must produce findings,
    // never large allocations or out-of-bounds access.
    for (std::uint32_t magic : {kKolyMagic, 0x00000000u, 0xFFFFFFFFu}) {
        Bytes image(1024, 0x00);
        patch_koly32(image, kKolyOffMagic, magic);
        patch_koly32(image, kKolyOffVersion, 4);
        patch_koly32(image, kKolyOffHeaderSize, 512);
        patch_koly64(image, kKolyOffDataForkOffset,
                     static_cast<std::uint64_t>(-1));
        patch_koly64(image, kKolyOffDataForkLength,
                     static_cast<std::uint64_t>(-1));
        patch_koly64(image, kKolyOffXmlOffset,
                     static_cast<std::uint64_t>(-1));
        patch_koly64(image, kKolyOffXmlLength,
                     static_cast<std::uint64_t>(-1));
        audit_must_not_crash(image, AuditOptions{});
    }
}

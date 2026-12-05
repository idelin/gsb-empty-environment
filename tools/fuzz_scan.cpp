// fuzz_scan - deterministic robustness sweep for exfat_guard.
// Scans every truncation prefix of the canonical image plus a large set of
// pseudo-random byte mutations through both the byte-view and block-reader
// entry points. It is intended to be run under ASan/UBSan but also works as a
// plain smoke test: the detector must never crash, throw or read out of bounds.

#include "exfat_guard/exfat_guard.hpp"
#include "exfat_micro_image.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

class VectorReader : public exfat_guard::IBlockReader {
public:
    explicit VectorReader(const std::vector<std::uint8_t>& data) : data_(data) {}
    std::uint64_t size() const override { return data_.size(); }
    bool read_at(std::uint64_t offset, void* buffer, std::size_t size) override {
        if (size == 0) {
            return true;
        }
        if (offset >= data_.size() || size > data_.size() - offset) {
            return false;
        }
        std::memcpy(buffer, data_.data() + offset, size);
        return true;
    }

private:
    const std::vector<std::uint8_t>& data_;
};

std::uint32_t lcg(std::uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

void exercise(const std::vector<std::uint8_t>& image, int& scans) {
    exfat_guard::ScanOptions options;
    const auto report = exfat_guard::scan_image(
        exfat_guard::ByteView(image.data(), image.size()), options);
    ++scans;
    VectorReader reader(image);
    const auto reader_report = exfat_guard::scan_reader(reader, options);
    ++scans;
    (void)report;
    (void)reader_report;
}

} // namespace

int main() {
    exfat_test::MicroImage canonical;
    int scans = 0;

    // Every prefix length (including empty and full).
    for (std::size_t length = 0; length <= canonical.image.size(); length += 1) {
        std::vector<std::uint8_t> prefix(canonical.image.begin(),
                                         canonical.image.begin() + length);
        exercise(prefix, scans);
    }
    // A few exact boundary prefixes.
    const std::size_t boundaries[] = {1, 511, 512, 513, 1024, 5631, 5632, 6143, 6144,
                                      6656, 11775, 11776, 12287, 12288, 12289};
    for (std::size_t length : boundaries) {
        if (length <= canonical.image.size()) {
            std::vector<std::uint8_t> prefix(canonical.image.begin(),
                                             canonical.image.begin() + length);
            exercise(prefix, scans);
        }
    }

    // Pseudo-random mutations at several intensities and seeds.
    for (std::uint32_t seed = 1; seed <= 64; ++seed) {
        std::uint32_t state = seed * 2654435761u;
        for (int round = 0; round < 200; ++round) {
            std::vector<std::uint8_t> mutated = canonical.image;
            const int mutations = 1 + static_cast<int>(lcg(state) % 8);
            for (int m = 0; m < mutations; ++m) {
                const std::size_t position =
                    static_cast<std::size_t>(lcg(state) % mutated.size());
                const int mode = lcg(state) % 4;
                if (mode == 0) {
                    mutated[position] = static_cast<std::uint8_t>(lcg(state) & 0xFFu);
                } else if (mode == 1) {
                    mutated[position] ^= static_cast<std::uint8_t>(lcg(state) & 0xFFu);
                } else if (mode == 2 && position + 4 <= mutated.size()) {
                    const std::uint32_t value = lcg(state);
                    std::memcpy(mutated.data() + position, &value, 4);
                } else {
                    mutated[position] = 0x00;
                }
            }
            exercise(mutated, scans);
        }
    }

    std::printf("fuzz_scan: completed %d scan calls without crashing\n", scans);
    return 0;
}

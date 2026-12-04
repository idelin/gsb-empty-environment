#include "erofs_guard/erofs_guard.hpp"
#include "erofs_fixture.hpp"

#include <cstdint>
#include <random>
#include <string>
#include <vector>

int main() {
    std::mt19937_64 rng(0xE0F5E1E2ULL);
    std::vector<std::uint8_t> random_image;

    for (int iteration = 0; iteration < 3000; ++iteration) {
        const std::size_t size = static_cast<std::size_t>(rng() % 9000U);
        random_image.resize(size);
        for (auto& byte : random_image) {
            byte = static_cast<std::uint8_t>(rng() & 0xffU);
        }
        const auto report = erofs_guard::scan_bytes(random_image);
        (void)report.format_json();
    }

    const auto valid = erofs_guard_test::build_valid_image();
    for (int iteration = 0; iteration < 500; ++iteration) {
        auto mutated = valid.image;
        const int mutations = static_cast<int>(rng() % 12U) + 1;
        for (int mutation = 0; mutation < mutations; ++mutation) {
            const std::size_t offset = static_cast<std::size_t>(rng() % mutated.size());
            mutated[offset] = static_cast<std::uint8_t>(rng() & 0xffU);
        }
        if (rng() & 1U) {
            mutated.resize(static_cast<std::size_t>(rng() % mutated.size()));
        }
        const auto report = erofs_guard::scan_bytes(mutated);
        (void)report.format_text();
    }

    return 0;
}

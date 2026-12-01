#include "test_helpers.hpp"
#include "test_suites.hpp"

namespace zns_test {

void runCrc32cTests() {
    const uint8_t known_input[] = {'1', '2', '3', '4', '5',
                                   '6', '7', '8', '9'};
    ZNS_CHECK_EQ(zns::crc32c(known_input, sizeof(known_input)),
                 0xE3069283U);
    ZNS_CHECK_EQ(zns::crc32c("123456789", 9U), 0xE3069283U);

    std::vector<uint8_t> bytes(4096);
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<uint8_t>(index * 37U + 11U);
    }
    const uint32_t original = zns::crc32c(bytes.data(), bytes.size());
    bytes[1234] ^= 0x01U;
    const uint32_t corrupted = zns::crc32c(bytes.data(), bytes.size());
    ZNS_CHECK(original != corrupted);

    const uint32_t first = zns::crc32c_update(0xFFFFFFFFU, known_input, 4);
    const uint32_t combined = zns::crc32c_update(first, known_input + 4, 5);
    ZNS_CHECK_EQ(combined ^ 0xFFFFFFFFU, 0xE3069283U);
}

}  // namespace zns_test

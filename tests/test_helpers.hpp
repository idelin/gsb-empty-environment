#ifndef AMDVI_TEST_HELPERS_HPP
#define AMDVI_TEST_HELPERS_HPP

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "amdvi/amdvi.hpp"
#include "amdvi/amdvi_layout.hpp"

namespace amdvi_test {

inline void putLe32(std::vector<uint8_t>& bytes, std::size_t offset,
                    uint32_t value) {
    for (int byte = 0; byte < 4; ++byte) {
        bytes[offset + static_cast<std::size_t>(byte)] =
            static_cast<uint8_t>(value >> (8 * byte));
    }
}

inline void putLe64(std::vector<uint8_t>& bytes, std::size_t offset,
                    uint64_t value) {
    putLe32(bytes, offset, static_cast<uint32_t>(value));
    putLe32(bytes, offset + 4, static_cast<uint32_t>(value >> 32));
}

inline amdvi::FlatMemoryImage::Block
makeBlock(uint64_t address, std::vector<uint8_t> bytes) {
    return amdvi::FlatMemoryImage::Block{address, std::move(bytes)};
}

inline std::vector<uint8_t> makeTable(uint64_t address,
                                      std::size_t byteSize) {
    (void)address;
    return std::vector<uint8_t>(byteSize, 0);
}

struct DteBuilder {
    std::vector<uint8_t> bytes;

    DteBuilder() : bytes(amdvi::layout::kDteSizeBytes, 0) {}

    DteBuilder& word(unsigned index, uint32_t value) {
        putLe32(bytes, index * 4u, value);
        return *this;
    }

    DteBuilder& valid(bool on = true) {
        bytes[0] |= static_cast<uint8_t>(on ? 1u : 0u);
        return *this;
    }

    DteBuilder& translation(bool on = true) {
        bytes[0] |= static_cast<uint8_t>(on ? (1u << 1) : 0u);
        return *this;
    }

    DteBuilder& interruptValid(bool on = true) {
        uint32_t current = 0;
        for (unsigned byte = 0; byte < 4; ++byte) {
            current |= static_cast<uint32_t>(bytes[byte]) << (8 * byte);
        }
        if (on) {
            current |= 1u << 12;
        } else {
            current &= ~(1u << 12);
        }
        putLe32(bytes, 0, current);
        return *this;
    }

    DteBuilder& guestVirtual(bool on = true) {
        bytes[5 * 4] |= static_cast<uint8_t>(on ? 1u : 0u);
        return *this;
    }

    DteBuilder& mode(uint32_t value) {
        bytes[4] = static_cast<uint8_t>(value & 0x7u);
        return *this;
    }

    DteBuilder& domain(uint32_t domainId) {
        putLe32(bytes, 4 * 4, domainId & amdvi::layout::dte::d4DomainMask);
        return *this;
    }

    DteBuilder& rootPointer(uint64_t address) {
        putLe32(bytes, 2 * 4, static_cast<uint32_t>(address));
        putLe32(bytes, 3 * 4,
                static_cast<uint32_t>(address >> 32) &
                    amdvi::layout::dte::d3RootHighMask);
        return *this;
    }

    DteBuilder& intCtl(uint32_t value) {
        uint32_t current = 0;
        for (unsigned byte = 0; byte < 4; ++byte) {
            current |= static_cast<uint32_t>(bytes[6 * 4 + byte])
                       << (8 * byte);
        }
        current = (current & ~0x3u) | (value & 0x3u);
        putLe32(bytes, 6 * 4, current);
        return *this;
    }

    DteBuilder& irtPointer(uint64_t address) {
        const uint32_t low = static_cast<uint32_t>(
            (address & 0x000000FFFFF000ULL) >>
            (amdvi::layout::kPageShift -
             amdvi::layout::dte::d6IrtLowShift));
        const uint32_t high =
            static_cast<uint32_t>((address >> 32) &
                                  amdvi::layout::dte::d7IrtHighMask);
        uint32_t current = 0;
        for (unsigned byte = 0; byte < 4; ++byte) {
            current |= static_cast<uint32_t>(bytes[6 * 4 + byte])
                       << (8 * byte);
        }
        current = (current & ~amdvi::layout::dte::d6IrtLowMask) |
                  (low & amdvi::layout::dte::d6IrtLowMask);
        putLe32(bytes, 6 * 4, current);
        putLe32(bytes, 7 * 4, high);
        return *this;
    }

    DteBuilder& reservedDword0(unsigned bit) {
        bytes[0] |= static_cast<uint8_t>(1u << bit);
        return *this;
    }
};

inline uint64_t makePte(uint64_t physicalAddress, bool present, bool read,
                        bool write, uint32_t nextLevel) {
    uint64_t entry = physicalAddress & amdvi::layout::pte::addressFieldMask;
    if (present) {
        entry |= uint64_t{1} << amdvi::layout::pte::bitPresent;
    }
    if (read) {
        entry |= uint64_t{1} << amdvi::layout::pte::bitIoRead;
    }
    if (write) {
        entry |= uint64_t{1} << amdvi::layout::pte::bitIoWrite;
    }
    entry |= static_cast<uint64_t>(nextLevel)
             << amdvi::layout::pte::nextLevelShift;
    return entry;
}

inline std::vector<uint8_t> buildBasicIrte(uint32_t destination,
                                          uint8_t vector,
                                          bool passPw = false,
                                          bool remapEn = true) {
    std::vector<uint8_t> bytes(amdvi::layout::kIrteSizeBytes, 0);
    uint32_t d0 = 0;
    if (remapEn) {
        d0 |= 1u << amdvi::layout::irte::b0RemapEn;
    }
    if (passPw) {
        d0 |= 1u << amdvi::layout::irte::b0PassPostWrite;
    }
    putLe32(bytes, 0, d0);
    putLe32(bytes, 4, static_cast<uint32_t>(vector));
    putLe32(bytes, 8, destination & amdvi::layout::irte::b2DestLowMask);
    putLe32(bytes, 12,
            (destination >> 8) & amdvi::layout::irte::b3DestHighMask);
    return bytes;
}

inline std::vector<uint8_t> buildVapicIrte(uint64_t guestPointer,
                                          bool sysMgt = false,
                                          bool passPw = false) {
    std::vector<uint8_t> bytes(amdvi::layout::kIrteSizeBytes, 0);
    uint32_t d0 = 1u << amdvi::layout::irte::b0RemapEn;
    if (sysMgt) {
        d0 |= 1u << amdvi::layout::irte::v0SysMgt;
    }
    if (passPw) {
        d0 |= 1u << amdvi::layout::irte::b0PassPostWrite;
    }
    putLe32(bytes, 0, d0);
    const uint64_t guestField =
        guestPointer >> amdvi::layout::irte::v3GaFieldShift;
    putLe32(bytes, 8, static_cast<uint32_t>(guestField));
    const uint32_t high =
        static_cast<uint32_t>(guestField >> 32) &
        amdvi::layout::irte::v3GaHighMask;
    putLe32(bytes, 12, high);
    return bytes;
}

inline amdvi::DevicePolicy makePolicy(uint32_t tenant,
                                      std::vector<uint32_t> domains) {
    amdvi::DevicePolicy policy;
    policy.tenantId = tenant;
    policy.allowedDomainIds = std::move(domains);
    policy.allowedApicIds = {42u};
    policy.allowedVectors = {amdvi::VectorWindow{32, 63}};
    policy.irteCount = 4;
    return policy;
}

struct TestRegistry {
    struct Case {
        std::string name;
        void (*function)();
    };
    std::vector<Case> cases;
    int failures = 0;

    static TestRegistry& instance() {
        static TestRegistry registry;
        return registry;
    }

    void add(const std::string& name, void (*function)()) {
        cases.push_back(Case{name, function});
    }

    int run() {
        for (const Case& testCase : cases) {
            try {
                testCase.function();
            } catch (const std::exception& exception) {
                ++failures;
                std::printf("[FAIL] %s: %s\n", testCase.name.c_str(),
                            exception.what());
                continue;
            }
            std::printf("[ OK ] %s\n", testCase.name.c_str());
        }
        std::printf("%zu tests, %d failures\n", cases.size(), failures);
        return failures == 0 ? 0 : 1;
    }
};

struct TestRegistrar {
    TestRegistrar(const std::string& name, void (*function)()) {
        TestRegistry::instance().add(name, function);
    }
};

#define TEST_CASE(name)                                                      \
    static void name();                                                      \
    static TestRegistrar registrar_##name(#name, name);                      \
    static void name()

#define EXPECT_TRUE(condition)                                               \
    do {                                                                     \
        if (!(condition)) {                                                  \
            throw std::runtime_error(std::string("EXPECT_TRUE failed: ") +   \
                                     #condition);                            \
        }                                                                    \
    } while (0)

#define EXPECT_EQ(a, b)                                                      \
    do {                                                                     \
        if (!((a) == (b))) {                                                 \
            throw std::runtime_error(std::string("EXPECT_EQ failed: ") +     \
                                     #a " == " #b);                          \
        }                                                                    \
    } while (0)

inline bool hasCode(const amdvi::DeviceReport& report,
                    amdvi::ErrorCode code) {
    for (const amdvi::Diagnostic& diagnostic : report.diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

inline const amdvi::DeviceReport*
findReport(const amdvi::VerificationReport& report, uint16_t deviceId) {
    for (const amdvi::DeviceReport& device : report.devices) {
        if (device.deviceId == deviceId) {
            return &device;
        }
    }
    return nullptr;
}

} // namespace amdvi_test

#endif

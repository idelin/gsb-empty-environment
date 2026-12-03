#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "tdisp_types.hpp"

namespace tdisp {

// Incremental SHA-256 used to fingerprint PCIe configuration space images so
// the monitor can detect any post-lock mutation without trusting the device.
class Sha256 {
public:
    Sha256() noexcept { reset(); }

    void reset() noexcept;
    void update(const uint8_t* data, std::size_t length) noexcept;
    void update(Span<const uint8_t> data) noexcept {
        update(data.data(), data.size());
    }
    ConfigDigest finish() noexcept;

    static ConfigDigest hash(Span<const uint8_t> data) noexcept {
        Sha256 engine;
        engine.update(data);
        return engine.finish();
    }

private:
    void processBlock(const uint8_t* block) noexcept;

    std::array<uint32_t, 8> state_{};
    std::array<uint8_t, 64> buffer_{};
    std::size_t bufferLength_ = 0;
    uint64_t totalLength_ = 0;
};

ConfigDigest digestConfigSpace(const std::vector<uint8_t>& configImage) noexcept;
ConfigDigest digestConfigSpace(const uint8_t* data,
                               std::size_t length) noexcept;

}  // namespace tdisp

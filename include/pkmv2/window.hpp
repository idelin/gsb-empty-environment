#pragma once

#include "pkmv2/bytes.hpp"

namespace pkmv2 {

enum class PnVerdict : std::uint8_t {
    Fresh,
    Replay,
    OutsideWindow
};

class PnWindow {
public:
    explicit PnWindow(std::size_t windowBits = 64);

    PnVerdict inspect(std::uint32_t packetNumber) const;
    void commit(std::uint32_t packetNumber);
    bool accept(std::uint32_t packetNumber);
    void reset();

    std::uint32_t highest() const;
    std::size_t windowSize() const;
    std::uint64_t bitmap() const;

private:
    std::size_t windowBits_;
    std::uint32_t highest_ = 0;
    std::uint64_t bitmap_ = 0;
};

}  // namespace pkmv2

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>

#include "ptp_security/ptp_types.hpp"

namespace ptpsec {

// Bounded modulo-65536 sliding replay window. Internally stores exact
// unwrapped sequence numbers in a fixed-size circular slot table.
class SequenceWindow {
public:
    enum class Check { Accept, Replay, OutsideWindow };

    explicit SequenceWindow(std::size_t capacity = 128);

    Check check(std::uint16_t sequence_id) const;
    void commit(std::uint16_t sequence_id);
    void reset();
    std::size_t capacity() const;
    bool initialized() const;

private:
    static int moduloDistance(std::uint16_t candidate, std::uint16_t highest);

    std::size_t capacity_;
    std::vector<std::uint64_t> slots_;
    bool initialized_ = false;
    std::uint64_t highest_unwrapped_ = 0;
};

struct ReplayKey {
    std::uint8_t domain_number = 0;
    PortIdentity source_port_identity;
    std::uint8_t message_type = 0;
    std::uint8_t spp = 0;

    bool operator<(const ReplayKey& other) const;
};

class ReplayWindowRegistry {
public:
    explicit ReplayWindowRegistry(std::size_t window_capacity = 128);

    SequenceWindow::Check check(const ReplayKey& key, std::uint16_t sequence_id) const;
    void commit(const ReplayKey& key, std::uint16_t sequence_id) const;
    void reset(const ReplayKey& key);
    void resetAll();

private:
    std::size_t window_capacity_;
    mutable std::map<ReplayKey, SequenceWindow> windows_;
};

} // namespace ptpsec

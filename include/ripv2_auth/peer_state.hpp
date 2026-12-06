#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace ripauth {

struct Ipv4Address {
    std::array<uint8_t, 4> octets{0, 0, 0, 0};

    Ipv4Address() = default;
    explicit Ipv4Address(std::array<uint8_t, 4> value) : octets(value) {}
    explicit Ipv4Address(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
        : octets{a, b, c, d} {}

    static Ipv4Address parse(const std::string& text, bool* valid = nullptr);
    std::string to_string() const;

    bool operator<(const Ipv4Address& other) const {
        return octets < other.octets;
    }
    bool operator==(const Ipv4Address& other) const {
        return octets == other.octets;
    }
};

struct NeighborKey {
    std::string interface_name;
    Ipv4Address source;

    bool operator<(const NeighborKey& other) const {
        if (interface_name != other.interface_name) {
            return interface_name < other.interface_name;
        }
        return source < other.source;
    }

    bool operator==(const NeighborKey& other) const {
        return interface_name == other.interface_name && source == other.source;
    }
};

enum class ReplayDecision {
    Accepted,
    Duplicate,
    Rollback
};

struct ReplayPolicy {
    int64_t silence_timeout_seconds = 300;
    bool accept_zero_after_timeout = true;
    bool reset_after_timeout = false;
};

class ReplayStateMachine {
public:
    ReplayDecision check_and_update(const NeighborKey& neighbor,
                                    uint32_t sequence,
                                    int64_t now_seconds,
                                    const ReplayPolicy& policy = ReplayPolicy{});

    void reset(const NeighborKey& neighbor);
    void reset_interface(const std::string& interface_name);
    size_t neighbor_count() const;
    bool last_sequence(const NeighborKey& neighbor, uint32_t& sequence) const;
    bool last_seen(const NeighborKey& neighbor, int64_t& timestamp) const;

private:
    struct NeighborState {
        bool initialized = false;
        uint32_t last_sequence = 0;
        int64_t last_seen_seconds = 0;
    };

    std::map<NeighborKey, NeighborState> states_;
};

class MonotonicSequence {
public:
    explicit MonotonicSequence(uint32_t initial = 0) : next_value_(initial) {}

    uint32_t next() {
        const uint32_t current = next_value_;
        ++next_value_;
        return current;
    }

    uint32_t current() const { return next_value_; }
    void reset(uint32_t value = 0) { next_value_ = value; }

private:
    uint32_t next_value_;
};

}  // namespace ripauth

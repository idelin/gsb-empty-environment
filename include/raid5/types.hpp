#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace raid5 {

using Bytes = std::vector<uint8_t>;

class RaidError : public std::runtime_error {
public:
    explicit RaidError(const std::string& message) : std::runtime_error(message) {}
};

struct RaidConfig {
    std::size_t block_size = 4096;
    uint32_t data_members = 4;
    uint32_t blocks_per_chunk = 1;
    uint64_t stripe_count = 16;

    uint32_t member_count() const { return data_members + 1; }
    uint64_t member_block_count() const {
        return static_cast<uint64_t>(blocks_per_chunk) * stripe_count;
    }
    uint64_t logical_block_count() const {
        return static_cast<uint64_t>(data_members) * blocks_per_chunk * stripe_count;
    }

    void validate() const {
        if (block_size < 512 || (block_size & (block_size - 1U)) != 0) {
            throw RaidError("block_size must be a power of two and at least 512");
        }
        if (data_members < 2) {
            throw RaidError("RAID-5 requires at least two data members plus parity");
        }
        if (blocks_per_chunk == 0) {
            throw RaidError("blocks_per_chunk must be non-zero");
        }
        if (stripe_count == 0) {
            throw RaidError("stripe_count must be non-zero");
        }
    }
};

struct Location {
    uint64_t stripe = 0;
    uint32_t data_index = 0;
    uint32_t block_in_chunk = 0;
    uint32_t parity_member = 0;
    uint32_t data_member = 0;
    uint64_t member_lba = 0;
    uint64_t logical_lba = 0;
    uint64_t stripe_key = 0;
};

class RaidGeometry {
public:
    explicit RaidGeometry(RaidConfig config) : config_(config) {
        config_.validate();
    }

    const RaidConfig& config() const { return config_; }

    uint32_t parity_member(uint64_t stripe) const {
        return static_cast<uint32_t>(stripe % config_.member_count());
    }

    uint32_t data_member(uint32_t data_index, uint64_t stripe) const {
        const uint32_t parity = parity_member(stripe);
        return data_index < parity ? data_index : data_index + 1;
    }

    uint64_t member_lba(uint64_t stripe, uint32_t block_in_chunk) const {
        return stripe * config_.blocks_per_chunk + block_in_chunk;
    }

    uint64_t logical_lba(uint64_t stripe, uint32_t data_index,
                         uint32_t block_in_chunk) const {
        return (stripe * config_.data_members + data_index) *
                   config_.blocks_per_chunk +
               block_in_chunk;
    }

    Location locate(uint64_t logical_lba) const {
        const uint64_t blocks_per_stripe =
            static_cast<uint64_t>(config_.data_members) * config_.blocks_per_chunk;
        if (logical_lba >= config_.logical_block_count()) {
            throw RaidError("logical LBA is outside the RAID-5 volume");
        }

        Location location;
        location.logical_lba = logical_lba;
        location.stripe = logical_lba / blocks_per_stripe;
        const uint64_t within = logical_lba % blocks_per_stripe;
        location.data_index = static_cast<uint32_t>(within / config_.blocks_per_chunk);
        location.block_in_chunk =
            static_cast<uint32_t>(within % config_.blocks_per_chunk);
        location.parity_member = parity_member(location.stripe);
        location.data_member =
            data_member(location.data_index, location.stripe);
        location.member_lba =
            member_lba(location.stripe, location.block_in_chunk);
        location.stripe_key =
            static_cast<uint64_t>(location.data_index) * config_.blocks_per_chunk +
            location.block_in_chunk;
        return location;
    }

    Location locate_stripe_key(uint64_t stripe, uint64_t stripe_key) const {
        const uint32_t data_index =
            static_cast<uint32_t>(stripe_key / config_.blocks_per_chunk);
        const uint32_t block_in_chunk =
            static_cast<uint32_t>(stripe_key % config_.blocks_per_chunk);
        Location location;
        location.stripe = stripe;
        location.data_index = data_index;
        location.block_in_chunk = block_in_chunk;
        location.parity_member = parity_member(stripe);
        location.data_member = data_member(data_index, stripe);
        location.member_lba = member_lba(stripe, block_in_chunk);
        location.stripe_key = stripe_key;
        location.logical_lba =
            logical_lba(stripe, data_index, block_in_chunk);
        return location;
    }

    Bytes xor_blocks(const Bytes& left, const Bytes& right) const {
        if (left.size() != config_.block_size || right.size() != config_.block_size) {
            throw RaidError("XOR operands must be one block");
        }
        Bytes result(config_.block_size);
        for (std::size_t i = 0; i < config_.block_size; ++i) {
            result[i] = static_cast<uint8_t>(left[i] ^ right[i]);
        }
        return result;
    }

    void xor_into(Bytes& destination, const Bytes& source) const {
        if (destination.size() != source.size()) {
            throw RaidError("XOR operand sizes differ");
        }
        for (std::size_t i = 0; i < destination.size(); ++i) {
            destination[i] = static_cast<uint8_t>(destination[i] ^ source[i]);
        }
    }

private:
    RaidConfig config_;
};

inline void xor_byte_range(uint8_t* destination, const uint8_t* source,
                          std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        destination[i] = static_cast<uint8_t>(destination[i] ^ source[i]);
    }
}

}  // namespace raid5

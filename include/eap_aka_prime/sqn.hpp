#pragma once

#include "eap_aka_prime/common.hpp"

namespace eapaka {

constexpr unsigned kDefaultSqnIndexBits = 5;
constexpr std::uint64_t kDefaultSqnDelta = 1ULL << 20;

struct SqnComponents {
    std::uint64_t sqn48 = 0;
    std::uint64_t seq = 0;
    std::uint8_t ind = 0;
};

SqnComponents split_sqn(std::uint64_t sqn48, unsigned index_bits = kDefaultSqnIndexBits);
std::uint64_t compose_sqn(std::uint64_t seq, std::uint8_t ind,
                         unsigned index_bits = kDefaultSqnIndexBits);
SqnComponents parse_sqn_bytes(ByteView six_bytes,
                               unsigned index_bits = kDefaultSqnIndexBits);
void encode_sqn_bytes(std::uint64_t sqn48, Byte* six_bytes);

class SqnWindow {
public:
    explicit SqnWindow(unsigned index_bits = kDefaultSqnIndexBits,
                       std::uint64_t delta = kDefaultSqnDelta);

    unsigned index_bits() const { return index_bits_; }
    std::uint64_t delta() const { return delta_; }
    std::size_t index_count() const { return std::size_t{1} << index_bits_; }

    bool has_index(std::uint8_t ind) const;
    std::uint64_t last_seq(std::uint8_t ind) const;
    void set_last_seq(std::uint8_t ind, std::uint64_t seq);

    Status check(const SqnComponents& candidate) const;
    Status check_and_advance(const SqnComponents& candidate);
    void advance(const SqnComponents& candidate);

private:
    unsigned index_bits_;
    std::uint64_t delta_;
    std::vector<std::uint64_t> last_seq_;
    std::vector<bool> initialized_;
};

class ResyncBudget {
public:
    explicit ResyncBudget(std::size_t hard_limit = 3) : hard_limit_(hard_limit) {}

    std::size_t hard_limit() const { return hard_limit_; }
    std::size_t used() const { return used_; }
    bool exhausted() const { return used_ >= hard_limit_; }

    bool consume();
    void reset();

private:
    std::size_t hard_limit_;
    std::size_t used_ = 0;
};

Status recover_sqn_from_auts(ByteView auts14, ByteView ak6, SqnComponents& recovered);
Bytes conceal_sqn_for_auts(const SqnComponents& local, ByteView ak6);

}  // namespace eapaka

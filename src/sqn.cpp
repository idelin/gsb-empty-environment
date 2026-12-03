#include "eap_aka_prime/sqn.hpp"
#include "eap_aka_prime/frame.hpp"

#include <algorithm>

namespace eapaka {

SqnComponents split_sqn(std::uint64_t sqn48, unsigned index_bits) {
    const std::uint64_t index_mask = (std::uint64_t{1} << index_bits) - 1U;
    SqnComponents result;
    result.sqn48 = sqn48 & ((std::uint64_t{1} << 48) - 1U);
    result.ind = static_cast<std::uint8_t>(result.sqn48 & index_mask);
    result.seq = result.sqn48 >> index_bits;
    return result;
}

std::uint64_t compose_sqn(std::uint64_t seq, std::uint8_t ind, unsigned index_bits) {
    const std::uint64_t index_mask = (std::uint64_t{1} << index_bits) - 1U;
    return ((seq << index_bits) | (static_cast<std::uint64_t>(ind) & index_mask)) &
           ((std::uint64_t{1} << 48) - 1U);
}

SqnComponents parse_sqn_bytes(ByteView six_bytes, unsigned index_bits) {
    return split_sqn(load_be48(six_bytes.data), index_bits);
}

void encode_sqn_bytes(std::uint64_t sqn48, Byte* six_bytes) {
    store_be48(six_bytes, sqn48);
}

SqnWindow::SqnWindow(unsigned index_bits, std::uint64_t delta)
    : index_bits_(index_bits),
      delta_(delta),
      last_seq_(std::size_t{1} << index_bits, 0),
      initialized_(std::size_t{1} << index_bits, false) {}

bool SqnWindow::has_index(std::uint8_t ind) const {
    return ind < index_count() && initialized_[ind];
}

std::uint64_t SqnWindow::last_seq(std::uint8_t ind) const {
    return ind < last_seq_.size() ? last_seq_[ind] : 0;
}

void SqnWindow::set_last_seq(std::uint8_t ind, std::uint64_t seq) {
    if (ind < last_seq_.size()) {
        last_seq_[ind] = seq;
        initialized_[ind] = true;
    }
}

Status SqnWindow::check(const SqnComponents& candidate) const {
    if (candidate.ind >= index_count()) {
        return Status::failure(Error::InvalidSqn, "SQN IND is outside the window table");
    }
    const std::uint64_t previous = last_seq_[candidate.ind];
    if (candidate.seq <= previous) {
        return Status::failure(Error::SqnReplay,
                               "SQN SEQ is not greater than SEQ_MS[IND]");
    }
    if (candidate.seq - previous > delta_) {
        return Status::failure(Error::SqnJumpTooLarge,
                               "SQN sequence step exceeds configured delta");
    }
    return Status::success();
}

void SqnWindow::advance(const SqnComponents& candidate) {
    if (candidate.ind < last_seq_.size()) {
        last_seq_[candidate.ind] = candidate.seq;
        initialized_[candidate.ind] = true;
    }
}

Status SqnWindow::check_and_advance(const SqnComponents& candidate) {
    Status status = check(candidate);
    if (status.ok()) {
        advance(candidate);
    }
    return status;
}

bool ResyncBudget::consume() {
    if (used_ >= hard_limit_) {
        return false;
    }
    ++used_;
    return true;
}

void ResyncBudget::reset() {
    used_ = 0;
}

Status recover_sqn_from_auts(ByteView auts14, ByteView ak6, SqnComponents& recovered) {
    if (auts14.size != kAutsLength || ak6.size != 6) {
        return Status::failure(Error::InvalidAuts, "AUTS must be 14 bytes and AK 6 bytes");
    }
    FixedBytes<6> concealed{};
    for (std::size_t i = 0; i < 6; ++i) {
        concealed[i] = static_cast<Byte>(auts14.data[i] ^ ak6.data[i]);
    }
    recovered = parse_sqn_bytes(ByteView{concealed});
    return Status::success();
}

Bytes conceal_sqn_for_auts(const SqnComponents& local, ByteView ak6) {
    FixedBytes<6> sqn_bytes{};
    encode_sqn_bytes(local.sqn48, sqn_bytes.data());
    Bytes auts_prefix(6, 0);
    for (std::size_t i = 0; i < 6; ++i) {
        auts_prefix[i] = static_cast<Byte>(sqn_bytes[i] ^ ak6.data[i]);
    }
    return auts_prefix;
}

}  // namespace eapaka

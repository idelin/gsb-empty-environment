// SPDX-License-Identifier: MIT

#include "doe/assembler.hpp"

#include <sstream>

namespace doe {

SequencedAssembler::SequencedAssembler(std::size_t max_bytes)
    : max_bytes_(max_bytes == 0 ? static_cast<std::size_t>(1U << 20)
                                : max_bytes) {
    buffer_.reserve(max_bytes_ < 4096 ? max_bytes_ : 4096);
}

void SequencedAssembler::reset() {
    buffer_.clear();
    next_seq_ = 0;
    finished_ = false;
}

Status SequencedAssembler::submit(std::uint32_t seq, const std::uint8_t* data,
                                  std::size_t size) {
    if (finished_) {
        return Status::failure(ErrorCode::InvalidSessionState,
                               "assembler already finished; reset before reuse");
    }
    if (size == 0) {
        return Status::failure(ErrorCode::FragmentSizeInvalid,
                              "empty fragment chunk rejected");
    }
    if (data == nullptr) {
        return Status::failure(ErrorCode::FragmentSizeInvalid,
                              "null fragment data");
    }
    if (seq != next_seq_) {
        std::ostringstream oss;
        oss << "fragment sequence mismatch: expected " << next_seq_
            << ", received " << seq << " (gap, duplicate or reorder)";
        return Status::failure(ErrorCode::BadFragmentSequence, oss.str());
    }
    if (buffer_.size() + size > max_bytes_) {
        return Status::failure(
            ErrorCode::LengthTooLarge,
            "reassembly exceeds configured maximum of " +
                std::to_string(max_bytes_) + " bytes");
    }
    buffer_.insert(buffer_.end(), data, data + size);
    ++next_seq_;
    return Status::success();
}

Status SequencedAssembler::submit(std::uint32_t seq,
                                  const std::vector<std::uint8_t>& chunk) {
    return submit(seq, chunk.data(), chunk.size());
}

Status SequencedAssembler::finish(std::size_t expected_total_bytes) {
    if (finished_) {
        return Status::failure(ErrorCode::InvalidSessionState,
                               "assembler finish called twice");
    }
    if (buffer_.size() != expected_total_bytes) {
        return Status::failure(
            ErrorCode::LengthMismatch,
            "reassembled length " + std::to_string(buffer_.size()) +
                " does not match expected " +
                std::to_string(expected_total_bytes) + " bytes");
    }
    finished_ = true;
    return Status::success();
}

std::vector<std::uint8_t> SequencedAssembler::take() {
    return std::move(buffer_);
}

} // namespace doe

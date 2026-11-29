#pragma once

#include "nvmetcp/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace nvmetcp {

class ByteRangeSet {
public:
    bool can_add(std::uint32_t offset, std::uint32_t length) const noexcept {
        if (length == 0U) {
            return false;
        }
        const std::uint64_t begin = offset;
        const std::uint64_t end = begin + length;
        for (const Range& range : ranges_) {
            if (begin < range.end && end > range.begin) {
                return false;
            }
        }
        return true;
    }

    bool add(std::uint32_t offset, std::uint32_t length) {
        if (!can_add(offset, length)) {
            return false;
        }
        Range added{offset, static_cast<std::uint64_t>(offset) + length};
        ranges_.push_back(added);
        std::sort(ranges_.begin(), ranges_.end(),
                  [](const Range& left, const Range& right) {
                      return left.begin < right.begin;
                  });
        merge();
        return true;
    }

    bool covers(std::uint64_t length) const noexcept {
        std::uint64_t covered = 0;
        for (const Range& range : ranges_) {
            if (range.begin > covered) {
                break;
            }
            if (range.end > covered) {
                covered = range.end;
            }
            if (covered >= length) {
                return true;
            }
        }
        return covered >= length;
    }

    std::uint64_t byte_count() const noexcept {
        std::uint64_t count = 0;
        for (const Range& range : ranges_) {
            count += range.end - range.begin;
        }
        return count;
    }

    std::uint32_t maximum_end() const noexcept {
        if (ranges_.empty()) {
            return 0;
        }
        const std::uint64_t end = ranges_.back().end;
        if (end > std::numeric_limits<std::uint32_t>::max()) {
            return std::numeric_limits<std::uint32_t>::max();
        }
        return static_cast<std::uint32_t>(end);
    }

    void clear() noexcept { ranges_.clear(); }

private:
    struct Range {
        std::uint32_t begin = 0;
        std::uint64_t end = 0;
    };

    void merge() {
        if (ranges_.size() < 2U) {
            return;
        }
        std::vector<Range> merged;
        merged.reserve(ranges_.size());
        for (const Range& range : ranges_) {
            if (merged.empty() ||
                range.begin > merged.back().end) {
                merged.push_back(range);
            } else if (range.end > merged.back().end) {
                merged.back().end = range.end;
            }
        }
        ranges_ = std::move(merged);
    }

    std::vector<Range> ranges_;
};

struct WriteCommandConfig {
    std::uint16_t cccid = 0;
    std::uint32_t total_length = 0;
    std::uint32_t in_capsule_length = 0;
    std::uint32_t io_capsule_size = kMinimumMaxH2cData;
    std::uint32_t max_h2c_data = kMinimumMaxH2cData;
    std::uint32_t max_r2t = 1;
    bool enforce_data_sequence = true;
};

// Controller-side state machine: issues R2T windows and verifies the
// resulting H2CData sequence.
class R2TController {
public:
    R2TController() = default;
    explicit R2TController(const WriteCommandConfig& config) {
        const FlowError error = reset(config);
        if (error) {
            throw std::invalid_argument(error.message);
        }
    }

    FlowError reset(const WriteCommandConfig& config) {
        if (config.max_h2c_data == 0U ||
            (config.max_h2c_data % 4U) != 0U) {
            return FlowError::make(FatalErrorStatus::UnsupportedParameter, 0,
                                   "MAXH2CDATA must be a non-zero "
                                   "multiple of four");
        }
        if (config.in_capsule_length > config.total_length) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange, 0,
                                   "in-capsule length exceeds total length");
        }
        if (config.in_capsule_length > config.io_capsule_size) {
            return FlowError::make(FatalErrorStatus::DataLimitExceeded, 0,
                                   "in-capsule length exceeds IOCCSZ");
        }
        config_ = config;
        received_.clear();
        granted_.clear();
        windows_.clear();
        used_ttags_.clear();
        next_ttag_ = 1;
        next_sequence_ = 0;
        started_ = true;
        complete_ = config.total_length == 0U;
        if (config.in_capsule_length != 0U) {
            received_.add(0, config.in_capsule_length);
        }
        return FlowError::none();
    }

    std::uint32_t outstanding_r2t_count() const noexcept {
        std::uint32_t count = 0;
        for (const Window& window : windows_) {
            if (!window.complete) {
                ++count;
            }
        }
        return count;
    }

    FlowError issue_r2t(R2t& output, std::uint32_t length = 0) {
        if (!started_) {
            return FlowError::make(FatalErrorStatus::PduSequenceError, 0,
                                   "R2T controller is not initialized");
        }
        if (complete_) {
            return FlowError::make(FatalErrorStatus::PduSequenceError, 0,
                                   "transfer is already complete");
        }
        if (outstanding_r2t_count() > config_.max_r2t) {
            return FlowError::make(FatalErrorStatus::R2tLimitExceeded,
                                   config_.max_r2t,
                                   "too many outstanding R2T PDUs");
        }

        const std::uint32_t start =
            std::max(config_.in_capsule_length, granted_.maximum_end());
        if (start >= config_.total_length) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange, start,
                                   "no unrequested data remains");
        }
        const std::uint32_t remaining = config_.total_length - start;
        if (length == 0U) {
            length = remaining;
        }
        if (length > remaining) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange, start,
                                   "R2T range exceeds command length");
        }

        std::uint16_t ttag = 0;
        bool found_ttag = false;
        for (std::uint32_t attempts = 0;
             attempts <= std::numeric_limits<std::uint16_t>::max();
             ++attempts) {
            ttag = next_ttag_++;
            if (ttag == 0U) {
                continue;
            }
            if (std::find(used_ttags_.begin(), used_ttags_.end(), ttag) ==
                used_ttags_.end()) {
                found_ttag = true;
                break;
            }
        }
        if (!found_ttag) {
            return FlowError::make(FatalErrorStatus::R2tLimitExceeded, 0,
                                   "no transfer tag is available");
        }
        used_ttags_.push_back(ttag);
        granted_.add(start, length);

        Window window;
        window.ttag = ttag;
        window.offset = start;
        window.length = length;
        windows_.push_back(window);

        output = R2t{};
        output.cccid = config_.cccid;
        output.ttag = ttag;
        output.r2t_offset = start;
        output.r2t_length = length;
        return FlowError::none();
    }

    FlowError receive_h2c_data(const H2cData& pdu) {
        if (!started_) {
            return FlowError::make(FatalErrorStatus::PduSequenceError, 0,
                                   "R2T controller is not initialized");
        }
        if (complete_) {
            return FlowError::make(FatalErrorStatus::PduSequenceError, 0,
                                   "H2CData received after completion");
        }
        if (pdu.cccid != config_.cccid) {
            return FlowError::make(FatalErrorStatus::PduSequenceError,
                                   pdu.cccid, "H2CData CCCID mismatch");
        }
        if (pdu.data_length != 0U &&
            pdu.data_length != pdu.data.size()) {
            return FlowError::make(FatalErrorStatus::InvalidPduHeader,
                                   pdu.data_length,
                                   "H2CData data length mismatch");
        }
        const std::uint32_t length =
            static_cast<std::uint32_t>(pdu.data.size());
        if (length == 0U) {
            return FlowError::make(FatalErrorStatus::InvalidPduHeader, 0,
                                   "empty H2CData PDU");
        }
        if (length > config_.max_h2c_data) {
            return FlowError::make(FatalErrorStatus::DataLimitExceeded,
                                   length,
                                   "H2CData exceeds MAXH2CDATA");
        }
        if (static_cast<std::uint64_t>(pdu.data_offset) + length >
            config_.total_length) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange,
                                   pdu.data_offset,
                                   "H2CData range exceeds command length");
        }

        Window* window = nullptr;
        for (Window& candidate : windows_) {
            if (candidate.ttag == pdu.ttag && !candidate.complete) {
                window = &candidate;
                break;
            }
        }
        if (window == nullptr) {
            return FlowError::make(FatalErrorStatus::PduSequenceError,
                                   pdu.ttag, "H2CData TTAG does not match R2T");
        }

        const std::uint64_t end =
            static_cast<std::uint64_t>(pdu.data_offset) + length;
        if (pdu.data_offset < window->offset ||
            end > static_cast<std::uint64_t>(window->offset) +
                      window->length) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange,
                                   pdu.data_offset,
                                   "H2CData lies outside the R2T window");
        }
        if (config_.enforce_data_sequence &&
            pdu.data_seq != next_sequence_) {
            return FlowError::make(FatalErrorStatus::PduSequenceError,
                                   pdu.data_seq,
                                   "H2CData data sequence mismatch");
        }
        if (!received_.can_add(pdu.data_offset, length) ||
            !window->received.can_add(pdu.data_offset, length)) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange,
                                   pdu.data_offset,
                                   "overlapping H2CData slices");
        }

        const std::uint64_t new_total =
            received_.byte_count() + static_cast<std::uint64_t>(length);
        if (pdu.last_pdu &&
            (new_total != config_.total_length ||
             end != config_.total_length)) {
            return FlowError::make(
                FatalErrorStatus::DataOutOfRange, pdu.data_offset,
                "LAST_PDU set before all command data was delivered");
        }

        received_.add(pdu.data_offset, length);
        window->received.add(pdu.data_offset, length);
        if (window->received.byte_count() == window->length) {
            window->complete = true;
        }
        ++next_sequence_;

        if (pdu.last_pdu) {
            if (!received_.covers(config_.total_length)) {
                return FlowError::make(
                    FatalErrorStatus::DataOutOfRange, pdu.data_offset,
                    "LAST_PDU leaves holes in the write payload");
            }
            complete_ = true;
        } else if (received_.covers(config_.total_length)) {
            return FlowError::make(
                FatalErrorStatus::DataOutOfRange, pdu.data_offset,
                "final H2CData is missing LAST_PDU");
        }
        return FlowError::none();
    }

    bool complete() const noexcept { return complete_; }
    std::uint32_t bytes_received() const noexcept {
        return static_cast<std::uint32_t>(received_.byte_count());
    }
    std::uint32_t next_data_offset() const noexcept {
        return std::max(config_.in_capsule_length,
                        granted_.maximum_end());
    }
    const WriteCommandConfig& config() const noexcept { return config_; }

private:
    struct Window {
        std::uint16_t ttag = 0;
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
        ByteRangeSet received;
        bool complete = false;
    };

    WriteCommandConfig config_;
    ByteRangeSet received_;
    ByteRangeSet granted_;
    std::vector<Window> windows_;
    std::vector<std::uint16_t> used_ttags_;
    std::uint16_t next_ttag_ = 1;
    std::uint32_t next_sequence_ = 0;
    bool started_ = false;
    bool complete_ = false;
};

// Host-side state machine: accepts R2T windows and emits MAXH2CDATA-sized
// H2CData slices with increasing data sequence numbers.
class HostWriteTransfer {
public:
    HostWriteTransfer(std::uint16_t cccid,
                      std::uint32_t total_length,
                      std::uint32_t max_h2c_data,
                      std::uint32_t max_r2t = 1,
                      std::uint32_t in_capsule_length = 0) {
        const FlowError error =
            reset(cccid, total_length, max_h2c_data, max_r2t,
                  in_capsule_length);
        if (error) {
            throw std::invalid_argument(error.message);
        }
    }

    FlowError reset(std::uint16_t cccid,
                    std::uint32_t total_length,
                    std::uint32_t max_h2c_data,
                    std::uint32_t max_r2t = 1,
                    std::uint32_t in_capsule_length = 0) {
        if (max_h2c_data == 0U || (max_h2c_data % 4U) != 0U) {
            return FlowError::make(FatalErrorStatus::UnsupportedParameter, 0,
                                   "MAXH2CDATA must be a non-zero multiple "
                                   "of four");
        }
        if (in_capsule_length > total_length) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange, 0,
                                   "in-capsule length exceeds total length");
        }
        cccid_ = cccid;
        total_length_ = total_length;
        max_h2c_data_ = max_h2c_data;
        max_r2t_ = max_r2t;
        windows_.clear();
        used_ttags_.clear();
        sent_.clear();
        granted_.clear();
        next_sequence_ = 0;
        complete_ = total_length == 0U;
        if (in_capsule_length != 0U) {
            sent_.add(0, in_capsule_length);
        }
        return FlowError::none();
    }

    FlowError accept_r2t(const R2t& r2t) {
        if (complete_) {
            return FlowError::make(FatalErrorStatus::PduSequenceError, 0,
                                   "R2T received after completion");
        }
        if (r2t.cccid != cccid_) {
            return FlowError::make(FatalErrorStatus::PduSequenceError,
                                   r2t.cccid, "R2T CCCID mismatch");
        }
        if (r2t.r2t_length == 0U) {
            return FlowError::make(FatalErrorStatus::InvalidPduHeader, 0,
                                   "empty R2T window");
        }
        const std::uint64_t end =
            static_cast<std::uint64_t>(r2t.r2t_offset) + r2t.r2t_length;
        if (end > total_length_) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange,
                                   r2t.r2t_offset,
                                   "R2T range exceeds command length");
        }
        if (outstanding_r2t_count() > max_r2t_) {
            return FlowError::make(FatalErrorStatus::R2tLimitExceeded,
                                   max_r2t_,
                                   "too many outstanding R2T PDUs");
        }
        if (std::find(used_ttags_.begin(), used_ttags_.end(), r2t.ttag) !=
            used_ttags_.end()) {
            return FlowError::make(FatalErrorStatus::PduSequenceError,
                                   r2t.ttag, "duplicate R2T TTAG");
        }
        if (!granted_.can_add(r2t.r2t_offset, r2t.r2t_length) ||
            !sent_.can_add(r2t.r2t_offset, r2t.r2t_length)) {
            return FlowError::make(FatalErrorStatus::DataOutOfRange,
                                   r2t.r2t_offset,
                                   "overlapping R2T window");
        }

        used_ttags_.push_back(r2t.ttag);
        granted_.add(r2t.r2t_offset, r2t.r2t_length);
        Window window;
        window.ttag = r2t.ttag;
        window.offset = r2t.r2t_offset;
        window.length = r2t.r2t_length;
        window.next_offset = r2t.r2t_offset;
        windows_.push_back(window);
        return FlowError::none();
    }

    std::vector<H2cData>
    build_h2c_data(const std::uint8_t* transfer_data,
                   std::size_t transfer_size) {
        std::vector<H2cData> output;
        if (complete_ || transfer_data == nullptr) {
            return output;
        }
        if (transfer_size > total_length_) {
            transfer_size = total_length_;
        }

        while (!complete_) {
            Window* next_window = nullptr;
            for (Window& window : windows_) {
                if (window.next_offset <
                    static_cast<std::uint64_t>(window.offset) +
                        window.length) {
                    if (next_window == nullptr ||
                        window.next_offset < next_window->next_offset) {
                        next_window = &window;
                    }
                }
            }
            if (next_window == nullptr) {
                break;
            }

            const std::uint64_t window_end =
                static_cast<std::uint64_t>(next_window->offset) +
                next_window->length;
            const std::uint64_t available_data =
                transfer_size > next_window->next_offset
                    ? static_cast<std::uint64_t>(transfer_size) -
                          next_window->next_offset
                    : 0U;
            if (available_data == 0U) {
                break;
            }
            const std::uint64_t chunk_64 =
                std::min<std::uint64_t>(
                    {static_cast<std::uint64_t>(max_h2c_data_),
                     window_end - next_window->next_offset,
                     available_data});
            if (chunk_64 == 0U ||
                chunk_64 >
                    std::numeric_limits<std::uint32_t>::max()) {
                break;
            }
            const std::uint32_t chunk =
                static_cast<std::uint32_t>(chunk_64);
            const std::uint32_t offset =
                static_cast<std::uint32_t>(next_window->next_offset);

            ByteRangeSet after = sent_;
            after.add(offset, chunk);
            const bool last = after.covers(total_length_);

            H2cData pdu;
            pdu.cccid = cccid_;
            pdu.ttag = next_window->ttag;
            pdu.data_offset = offset;
            pdu.data_length = chunk;
            pdu.data_seq = next_sequence_;
            pdu.last_pdu = last;
            pdu.data.assign(
                transfer_data + static_cast<std::ptrdiff_t>(offset),
                transfer_data +
                    static_cast<std::ptrdiff_t>(offset + chunk));
            output.push_back(std::move(pdu));

            sent_.add(offset, chunk);
            next_window->next_offset += chunk;
            ++next_sequence_;
            if (last) {
                complete_ = true;
            }
        }
        return output;
    }

    std::vector<H2cData>
    build_h2c_data(const std::vector<std::uint8_t>& transfer_data) {
        return build_h2c_data(transfer_data.data(), transfer_data.size());
    }

    std::uint32_t outstanding_r2t_count() const noexcept {
        std::uint32_t count = 0;
        for (const Window& window : windows_) {
            if (window.next_offset <
                static_cast<std::uint64_t>(window.offset) + window.length) {
                ++count;
            }
        }
        return count;
    }

    bool complete() const noexcept { return complete_; }
    std::uint32_t bytes_sent() const noexcept {
        return static_cast<std::uint32_t>(sent_.byte_count());
    }

private:
    struct Window {
        std::uint16_t ttag = 0;
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
        std::uint64_t next_offset = 0;
    };

    std::uint16_t cccid_ = 0;
    std::uint32_t total_length_ = 0;
    std::uint32_t max_h2c_data_ = 0;
    std::uint32_t max_r2t_ = 1;
    std::vector<Window> windows_;
    std::vector<std::uint16_t> used_ttags_;
    ByteRangeSet sent_;
    ByteRangeSet granted_;
    std::uint32_t next_sequence_ = 0;
    bool complete_ = false;
};

// Host-side read reassembler.  Slices may be supplied out of order, but at
// completion they must exactly cover the requested byte range with no
// overlaps and no holes.
class C2HDataAssembler {
public:
    C2HDataAssembler(std::uint16_t cccid,
                     std::uint32_t expected_length,
                     std::uint16_t expected_ttag = 0,
                     bool enforce_ttag = false)
        : cccid_(cccid),
          expected_length_(expected_length),
          expected_ttag_(expected_ttag),
          enforce_ttag_(enforce_ttag),
          data_(expected_length, 0) {}

    FlowError consume(const C2hData& pdu) {
        if (failed_) {
            return last_error_;
        }
        if (command_complete_) {
            return fail(FlowError::make(
                FatalErrorStatus::PduSequenceError, pdu.data_offset,
                "C2HData received after command completion"));
        }
        if (pdu.cccid != cccid_) {
            return fail(FlowError::make(FatalErrorStatus::PduSequenceError,
                                        pdu.cccid,
                                        "C2HData CCCID mismatch"));
        }
        if (enforce_ttag_ && pdu.ttag != expected_ttag_) {
            return fail(FlowError::make(FatalErrorStatus::PduSequenceError,
                                        pdu.ttag,
                                        "C2HData TTAG mismatch"));
        }
        if (pdu.data_length != 0U &&
            pdu.data_length != pdu.data.size()) {
            return fail(FlowError::make(
                FatalErrorStatus::InvalidPduHeader, pdu.data_length,
                "C2HData data length mismatch"));
        }
        const std::uint32_t length =
            static_cast<std::uint32_t>(pdu.data.size());
        if (length == 0U) {
            return fail(FlowError::make(
                FatalErrorStatus::InvalidPduHeader, pdu.data_offset,
                "empty C2HData PDU"));
        }
        if (pdu.last_pdu == false && pdu.success) {
            return fail(FlowError::make(
                FatalErrorStatus::InvalidPduHeader, pdu.data_offset,
                "SUCCESS flag requires LAST_PDU"));
        }
        if (static_cast<std::uint64_t>(pdu.data_offset) + length >
            expected_length_) {
            return fail(FlowError::make(
                FatalErrorStatus::DataOutOfRange, pdu.data_offset,
                "C2HData range exceeds read length"));
        }
        if (!received_.can_add(pdu.data_offset, length)) {
            return fail(FlowError::make(
                FatalErrorStatus::DataOutOfRange, pdu.data_offset,
                "overlapping C2HData slices"));
        }
        if (saw_last_ && pdu.last_pdu) {
            return fail(FlowError::make(
                FatalErrorStatus::PduSequenceError, pdu.data_offset,
                "duplicate LAST_PDU"));
        }

        std::copy(pdu.data.begin(), pdu.data.end(),
                  data_.begin() +
                      static_cast<std::ptrdiff_t>(pdu.data_offset));
        received_.add(pdu.data_offset, length);

        if (pdu.last_pdu) {
            if (pdu.success && !received_.covers(expected_length_)) {
                return fail(FlowError::make(
                    FatalErrorStatus::DataOutOfRange, pdu.data_offset,
                    "LAST_PDU leaves holes in the read payload"));
            }
            saw_last_ = true;
            if (pdu.success) {
                data_complete_ = true;
                command_complete_ = true;
                implicit_success_ = true;
            }
        }
        if (saw_last_ && received_.covers(expected_length_)) {
            data_complete_ = true;
        }
        if (received_.covers(expected_length_) && !saw_last_) {
            return fail(FlowError::make(
                FatalErrorStatus::PduSequenceError, pdu.data_offset,
                "all C2HData bytes arrived without LAST_PDU"));
        }
        return FlowError::none();
    }

    FlowError accept_capsule_resp(const CapsuleResp&) {
        if (failed_) {
            return last_error_;
        }
        if (!data_complete_) {
            return fail(FlowError::make(
                FatalErrorStatus::PduSequenceError, 0,
                "CapsuleResp arrived before all C2HData bytes"));
        }
        if (command_complete_) {
            return fail(FlowError::make(
                FatalErrorStatus::PduSequenceError, 0,
                "CapsuleResp arrived after implicit SUCCESS completion"));
        }
        command_complete_ = true;
        return FlowError::none();
    }

    bool data_complete() const noexcept { return data_complete_; }
    bool command_complete() const noexcept { return command_complete_; }
    bool implicit_success() const noexcept { return implicit_success_; }
    bool failed() const noexcept { return failed_; }
    bool saw_last_pdu() const noexcept { return saw_last_; }
    const FlowError& last_error() const noexcept { return last_error_; }

    std::uint32_t bytes_received() const noexcept {
        return static_cast<std::uint32_t>(received_.byte_count());
    }
    std::uint32_t expected_length() const noexcept {
        return expected_length_;
    }
    const std::vector<std::uint8_t>& data() const noexcept { return data_; }

private:
    FlowError fail(FlowError error) {
        failed_ = true;
        last_error_ = std::move(error);
        return last_error_;
    }

    std::uint16_t cccid_ = 0;
    std::uint32_t expected_length_ = 0;
    std::uint16_t expected_ttag_ = 0;
    bool enforce_ttag_ = false;
    std::vector<std::uint8_t> data_;
    ByteRangeSet received_;
    bool saw_last_ = false;
    bool data_complete_ = false;
    bool command_complete_ = false;
    bool implicit_success_ = false;
    bool failed_ = false;
    FlowError last_error_;
};

} // namespace nvmetcp

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "ibrc/bytes.hpp"
#include "ibrc/headers.hpp"
#include "ibrc/memory.hpp"
#include "ibrc/packet.hpp"
#include "ibrc/psn.hpp"
#include "ibrc/types.hpp"

namespace ibrc {

inline constexpr std::uint8_t kRnrMaxTimerIndex = 16;

// RNR timer encoding: 0.01 ms * 2^index.  The 5-bit field is clamped to the
// documented 655.36 ms maximum (index 16).
constexpr std::uint64_t rnr_timer_us(std::uint8_t timer_index) noexcept {
    std::uint32_t index = static_cast<std::uint32_t>(timer_index) & 0x1Fu;
    if (index > kRnrMaxTimerIndex) {
        index = kRnrMaxTimerIndex;
    }
    return 10ull << index;
}

struct QpConfig {
    std::uint32_t local_qp = 1;
    std::uint32_t remote_qp = 1;
    std::uint16_t pkey = 0xFFFFu;
    std::uint32_t mtu = 256;
    std::uint32_t max_outstanding_packets = 32;
    // 7 is the IB "infinite" value for both retry counters.
    std::uint32_t retry_limit = 7;
    std::uint32_t rnr_retry_limit = 7;
    std::uint64_t retransmit_timeout_us = 100000;
    std::uint32_t initial_send_psn = 0;
    std::uint32_t initial_expected_psn = 0;
    std::size_t max_message_bytes = 1u << 20;
    std::size_t duplicate_cache_messages = 64;
    std::uint32_t max_read_jobs = 16;
    bool ack_every_packet = false;
};

struct WorkRequest {
    MessageOp op = MessageOp::Send;
    std::uint32_t wr_id = 0;
    std::uint64_t remote_address = 0;
    std::uint32_t rkey = 0;
    std::vector<std::uint8_t> data;
    std::uint32_t read_length = 0;
    AtomicOp atomic_op = AtomicOp::FetchAdd;
    std::uint64_t atomic_operand_a = 0;
    std::uint64_t atomic_operand_b = 0;
    bool signaled = true;
    bool solicited = false;
    bool has_imm = false;
    std::uint32_t immediate = 0;
    bool ack_req = true;

    static WorkRequest make_send(std::uint32_t wr_id,
                                 std::vector<std::uint8_t> payload,
                                 bool signaled = true) {
        WorkRequest wr;
        wr.op = MessageOp::Send;
        wr.wr_id = wr_id;
        wr.data = std::move(payload);
        wr.signaled = signaled;
        return wr;
    }

    static WorkRequest make_write(std::uint32_t wr_id,
                                  std::uint64_t remote_address,
                                  std::uint32_t rkey,
                                  std::vector<std::uint8_t> payload,
                                  bool signaled = true) {
        WorkRequest wr;
        wr.op = MessageOp::Write;
        wr.wr_id = wr_id;
        wr.remote_address = remote_address;
        wr.rkey = rkey;
        wr.data = std::move(payload);
        wr.signaled = signaled;
        return wr;
    }

    static WorkRequest make_read(std::uint32_t wr_id,
                                 std::uint64_t remote_address,
                                 std::uint32_t rkey, std::uint32_t length,
                                 bool signaled = true) {
        WorkRequest wr;
        wr.op = MessageOp::Read;
        wr.wr_id = wr_id;
        wr.remote_address = remote_address;
        wr.rkey = rkey;
        wr.read_length = length;
        wr.signaled = signaled;
        return wr;
    }

    static WorkRequest make_atomic_fetch_add(std::uint32_t wr_id,
                                             std::uint64_t remote_address,
                                             std::uint32_t rkey,
                                             std::uint64_t addend,
                                             bool signaled = true) {
        WorkRequest wr;
        wr.op = MessageOp::Atomic;
        wr.wr_id = wr_id;
        wr.remote_address = remote_address;
        wr.rkey = rkey;
        wr.atomic_op = AtomicOp::FetchAdd;
        wr.atomic_operand_a = addend;
        wr.signaled = signaled;
        return wr;
    }

    static WorkRequest make_atomic_compare_swap(
        std::uint32_t wr_id, std::uint64_t remote_address, std::uint32_t rkey,
        std::uint64_t compare, std::uint64_t swap, bool signaled = true) {
        WorkRequest wr;
        wr.op = MessageOp::Atomic;
        wr.wr_id = wr_id;
        wr.remote_address = remote_address;
        wr.rkey = rkey;
        wr.atomic_op = AtomicOp::CompareSwap;
        wr.atomic_operand_a = compare;
        wr.atomic_operand_b = swap;
        wr.signaled = signaled;
        return wr;
    }
};

struct RecvRequest {
    std::uint32_t wr_id = 0;
    std::size_t capacity = 0;
};

struct SendCompletion {
    std::uint32_t wr_id = 0;
    MessageOp op = MessageOp::Send;
    bool success = true;
    QpErrorCode error = QpErrorCode::None;
    std::vector<std::uint8_t> result;
    std::uint64_t atomic_result = 0;
};

struct RecvCompletion {
    std::uint32_t wr_id = 0;
    MessageOp op = MessageOp::Send;
    bool success = true;
    QpErrorCode error = QpErrorCode::None;
    bool has_imm = false;
    std::uint32_t immediate = 0;
    std::uint64_t remote_address = 0;
    std::vector<std::uint8_t> data;
};

class RcQp {
public:
    explicit RcQp(QpConfig config = QpConfig(),
                  MemoryRegion* memory = nullptr)
        : config_(config),
          memory_(memory),
          reassembler_(config.max_message_bytes) {
        if (config_.mtu == 0) {
            config_.mtu = 1;
        }
        if (config_.max_outstanding_packets == 0) {
            config_.max_outstanding_packets = 1;
        }
        if (config_.duplicate_cache_messages == 0) {
            config_.duplicate_cache_messages = 1;
        }
        reset();
    }

    void set_memory(MemoryRegion* memory) noexcept { memory_ = memory; }
    MemoryRegion* memory() noexcept { return memory_; }
    const MemoryRegion* memory() const noexcept { return memory_; }

    const QpConfig& config() const noexcept { return config_; }
    QpState state() const noexcept { return state_; }
    QpErrorCode error() const noexcept { return error_; }
    std::uint32_t send_psn() const noexcept { return send_psn_; }
    std::uint32_t expected_psn() const noexcept { return expected_psn_; }
    std::uint32_t acked_psn() const noexcept { return acked_psn_; }
    std::uint32_t msn() const noexcept { return msn_; }
    std::uint32_t retry_count() const noexcept { return retry_count_; }
    std::uint32_t rnr_retry_count() const noexcept {
        return rnr_retry_count_;
    }
    std::uint32_t read_inflight() const noexcept { return read_inflight_; }
    std::size_t outstanding_send_jobs() const noexcept {
        return send_jobs_.size();
    }
    std::size_t posted_recv_count() const noexcept {
        return recv_queue_.size();
    }

    void reset() {
        state_ = QpState::Reset;
        error_ = QpErrorCode::None;
        send_psn_ = psn_normalize(config_.initial_send_psn);
        acked_psn_ = psn_sub(send_psn_, 1);
        tx_psn_ = send_psn_;
        sent_upto_psn_ = acked_psn_;
        expected_psn_ = psn_normalize(config_.initial_expected_psn);
        msn_ = 0;
        retry_count_ = 0;
        rnr_retry_count_ = 0;
        read_inflight_ = 0;
        rnr_nak_index_ = 0;
        rnr_pause_active_ = false;
        rnr_pause_until_us_ = 0;
        rnr_resume_psn_ = 0;
        seq_nak_sent_ = false;
        now_us_ = 0;
        send_jobs_.clear();
        recv_queue_.clear();
        send_cq_.clear();
        recv_cq_.clear();
        control_out_.clear();
        cache_.clear();
        pending_reads_.clear();
        pending_atomics_.clear();
        reassembler_.reset();
    }

    bool init() {
        if (state_ != QpState::Reset) {
            return false;
        }
        state_ = QpState::Init;
        return true;
    }

    bool rtr() {
        if (state_ != QpState::Init) {
            return false;
        }
        expected_psn_ = psn_normalize(config_.initial_expected_psn);
        seq_nak_sent_ = false;
        state_ = QpState::Rtr;
        return true;
    }

    bool rts() {
        if (state_ != QpState::Rtr) {
            return false;
        }
        state_ = QpState::Rts;
        return true;
    }

    bool transition_to_error(QpErrorCode code) {
        if (state_ == QpState::Error || code == QpErrorCode::None) {
            return false;
        }
        enter_error(code);
        return true;
    }

    bool post_recv(std::uint32_t wr_id, std::size_t capacity) {
        if (state_ != QpState::Rtr && state_ != QpState::Rts) {
            return false;
        }
        RecvRequest request;
        request.wr_id = wr_id;
        request.capacity = capacity;
        recv_queue_.push_back(request);
        return true;
    }

    bool post_send(const WorkRequest& request) {
        if (state_ != QpState::Rts) {
            return false;
        }
        if ((request.op == MessageOp::Send ||
             request.op == MessageOp::Write) &&
            (request.data.size() > config_.max_message_bytes ||
             request.data.size() >
                 static_cast<std::size_t>(
                     std::numeric_limits<std::uint32_t>::max()))) {
            return false;
        }
        if (request.op == MessageOp::Read &&
            static_cast<std::size_t>(request.read_length) >
                config_.max_message_bytes) {
            return false;
        }
        if (request.op == MessageOp::Atomic &&
            request.atomic_op != AtomicOp::FetchAdd &&
            request.atomic_op != AtomicOp::CompareSwap) {
            return false;
        }

        std::vector<Packet> packets;
        switch (request.op) {
            case MessageOp::Send:
            case MessageOp::Write: {
                SegmentedMessage segmented = segment_send_or_write(
                    request.op, request.data, send_psn_, config_.mtu,
                    config_.pkey, config_.remote_qp,
                    request.remote_address, request.rkey, request.has_imm,
                    request.immediate, request.ack_req);
                packets = std::move(segmented.packets);
                break;
            }
            case MessageOp::Read: {
                SegmentedMessage segmented = segment_read_request(
                    request.remote_address, request.rkey,
                    request.read_length, send_psn_, config_.pkey,
                    config_.remote_qp);
                packets = std::move(segmented.packets);
                break;
            }
            case MessageOp::Atomic: {
                packets.push_back(make_atomic_request(
                    request.atomic_op, request.atomic_operand_a,
                    request.atomic_operand_b, request.remote_address,
                    request.rkey, send_psn_, config_.pkey,
                    config_.remote_qp));
                break;
            }
        }
        if (packets.empty()) {
            return false;
        }
        if (request.op == MessageOp::Send || request.op == MessageOp::Write) {
            apply_ack_pacing(packets, request.ack_req);
        }
        if (request.solicited) {
            for (Packet& packet : packets) {
                packet.bth.solicited = true;
            }
        }

        std::shared_ptr<SendJob> job = make_job(request, std::move(packets));
        if (request.op == MessageOp::Read) {
            pending_reads_.push_back(
                PendingRead{request.wr_id, job->base_psn,
                            request.read_length, request.signaled});
        } else if (request.op == MessageOp::Atomic) {
            pending_atomics_.push_back(
                PendingAtomic{request.wr_id, job->base_psn,
                              request.signaled});
        }
        return true;
    }

    void receive(const Packet& packet) { receive_at(packet, now_us_); }

    void receive(const Packet& packet, std::uint64_t now_us) {
        receive_at(packet, now_us);
    }

    std::vector<Packet> poll(std::uint64_t now_us) {
        now_us_ = now_us;
        std::vector<Packet> out;
        if (state_ == QpState::Error) {
            return out;
        }
        drain_control(out);
        if (state_ != QpState::Rts) {
            return out;
        }

        if (rnr_pause_active_) {
            if (now_us_ < rnr_pause_until_us_) {
                return out;
            }
            const std::uint32_t resume_psn = rnr_resume_psn_;
            rnr_pause_active_ = false;
            tx_psn_ = psn_add(resume_psn, 1);
            if (psn_delta(resume_psn, acked_psn_) > 0) {
                send_packet_at(resume_psn, now_us_, out);
            }
            return out;
        }

        check_retransmit_timeout();
        if (state_ != QpState::Rts) {
            return out;
        }
        transmit(now_us_, out);
        return out;
    }

    std::vector<SendCompletion> take_send_completions() {
        std::vector<SendCompletion> out(send_cq_.begin(), send_cq_.end());
        send_cq_.clear();
        return out;
    }

    std::vector<RecvCompletion> take_recv_completions() {
        std::vector<RecvCompletion> out(recv_cq_.begin(), recv_cq_.end());
        recv_cq_.clear();
        return out;
    }

    std::optional<std::uint64_t> next_timer_deadline() const {
        if (state_ == QpState::Error) {
            return std::nullopt;
        }
        std::optional<std::uint64_t> result;
        if (rnr_pause_active_) {
            return rnr_pause_until_us_;
        }
        if (config_.retransmit_timeout_us != 0) {
            const std::optional<std::uint64_t> earliest =
                earliest_unacked_tx();
            if (earliest.has_value()) {
                const std::uint64_t deadline =
                    *earliest + config_.retransmit_timeout_us;
                if (!result.has_value() || deadline < *result) {
                    result = deadline;
                }
            }
        }
        return result;
    }

private:
    struct SendJob {
        WorkRequest wr;
        std::uint32_t base_psn = 0;
        std::vector<Packet> packets;
        std::vector<std::uint64_t> last_tx_us;
        bool response_job = false;
        bool counts_read_resource = false;
        bool completed = false;
    };

    struct CachedMessage {
        std::uint32_t start_psn = 0;
        std::uint32_t packet_count = 1;
        MessageFamily family = MessageFamily::Unknown;
        std::vector<Packet> response_packets;
    };

    struct PendingRead {
        std::uint32_t wr_id = 0;
        std::uint32_t request_psn = 0;
        std::size_t length = 0;
        bool signaled = true;
    };

    struct PendingAtomic {
        std::uint32_t wr_id = 0;
        std::uint32_t request_psn = 0;
        bool signaled = true;
    };

    std::shared_ptr<SendJob> make_job(const WorkRequest& wr,
                                      std::vector<Packet> packets) {
        auto job = std::make_shared<SendJob>();
        job->wr = wr;
        job->base_psn = packets.front().bth.psn;
        job->packets = std::move(packets);
        job->last_tx_us.assign(
            job->packets.size(), std::numeric_limits<std::uint64_t>::max());
        send_psn_ = psn_add(job->base_psn,
                            static_cast<std::uint32_t>(job->packets.size()));
        send_jobs_.push_back(job);
        return job;
    }

    void enqueue_response(std::vector<Packet> packets, bool counts_read) {
        if (packets.empty()) {
            return;
        }
        const bool request_ack = packets.back().bth.ack_req;
        apply_ack_pacing(packets, request_ack);
        auto job = std::make_shared<SendJob>();
        job->base_psn = packets.front().bth.psn;
        job->packets = std::move(packets);
        job->last_tx_us.assign(
            job->packets.size(), std::numeric_limits<std::uint64_t>::max());
        job->response_job = true;
        job->counts_read_resource = counts_read;
        send_psn_ = psn_add(job->base_psn,
                            static_cast<std::uint32_t>(job->packets.size()));
        send_jobs_.push_back(job);
        if (counts_read) {
            ++read_inflight_;
        }
    }

    std::shared_ptr<SendJob> find_job(std::uint32_t psn) const {
        for (const auto& job : send_jobs_) {
            const std::int32_t offset = psn_delta(psn, job->base_psn);
            if (offset >= 0 &&
                static_cast<std::size_t>(offset) < job->packets.size()) {
                return job;
            }
        }
        return nullptr;
    }

    void apply_ack_pacing(std::vector<Packet>& packets,
                          bool request_ack) const {
        if (packets.empty()) {
            return;
        }
        const std::size_t stride =
            static_cast<std::size_t>(config_.max_outstanding_packets);
        const std::size_t count = packets.size();
        if (count <= stride) {
            if (request_ack) {
                packets.back().bth.ack_req = true;
            }
            return;
        }
        for (std::size_t index = 0; index < count; ++index) {
            const bool periodic = ((index + 1u) % stride) == 0;
            const bool last = (index + 1u) == count;
            if (periodic || (last && request_ack)) {
                packets[index].bth.ack_req = true;
            }
        }
    }

    std::uint32_t outstanding_packets() const noexcept {
        const std::int32_t delta = psn_delta(sent_upto_psn_, acked_psn_);
        if (delta <= 0) {
            return 0;
        }
        return static_cast<std::uint32_t>(delta);
    }

    bool first_unacked_base(std::uint32_t* out) const {
        for (const auto& job : send_jobs_) {
            if (job->completed || job->packets.empty()) {
                continue;
            }
            const std::uint32_t last = psn_add(
                job->base_psn,
                static_cast<std::uint32_t>(job->packets.size() - 1u));
            if (psn_delta(last, acked_psn_) > 0) {
                *out = job->base_psn;
                return true;
            }
        }
        return false;
    }

    bool send_packet_at(std::uint32_t psn, std::uint64_t now_us,
                        std::vector<Packet>& out) {
        std::shared_ptr<SendJob> job = find_job(psn);
        if (!job) {
            return false;
        }
        const std::int32_t offset = psn_delta(psn, job->base_psn);
        if (offset < 0 ||
            static_cast<std::size_t>(offset) >= job->packets.size()) {
            return false;
        }
        const std::size_t index = static_cast<std::size_t>(offset);
        job->last_tx_us[index] = now_us;
        if (psn_delta(psn, sent_upto_psn_) > 0) {
            sent_upto_psn_ = psn;
        }
        out.push_back(job->packets[index]);
        return true;
    }

    void transmit(std::uint64_t now_us, std::vector<Packet>& out) {
        std::uint32_t guard = 0;
        while (psn_delta(tx_psn_, send_psn_) < 0) {
            std::shared_ptr<SendJob> job = find_job(tx_psn_);
            if (!job) {
                break;
            }
            const bool is_new = psn_delta(tx_psn_, sent_upto_psn_) > 0;
            if (is_new &&
                outstanding_packets() >= config_.max_outstanding_packets) {
                break;
            }
            if (!send_packet_at(tx_psn_, now_us, out)) {
                break;
            }
            tx_psn_ = psn_add(tx_psn_, 1);
            ++guard;
            if (guard > (1u << 20)) {
                break;
            }
        }
    }

    std::optional<std::uint64_t> earliest_unacked_tx() const {
        std::uint64_t earliest = std::numeric_limits<std::uint64_t>::max();
        for (const auto& job : send_jobs_) {
            for (std::size_t index = 0; index < job->packets.size(); ++index) {
                const std::uint32_t psn = psn_add(
                    job->base_psn, static_cast<std::uint32_t>(index));
                if (psn_delta(psn, acked_psn_) <= 0) {
                    continue;
                }
                if (psn_delta(psn, sent_upto_psn_) > 0) {
                    continue;
                }
                earliest = std::min(earliest, job->last_tx_us[index]);
            }
        }
        if (earliest == std::numeric_limits<std::uint64_t>::max()) {
            return std::nullopt;
        }
        return earliest;
    }

    void check_retransmit_timeout() {
        if (config_.retransmit_timeout_us == 0) {
            return;
        }
        const std::optional<std::uint64_t> earliest = earliest_unacked_tx();
        if (!earliest.has_value() || now_us_ < *earliest) {
            return;
        }
        if (now_us_ - *earliest >= config_.retransmit_timeout_us) {
            trigger_retry();
        }
    }

    void trigger_retry() {
        if (state_ != QpState::Rts) {
            return;
        }
        std::uint32_t base = 0;
        if (!first_unacked_base(&base)) {
            return;
        }
        ++retry_count_;
        if (config_.retry_limit != 7 &&
            retry_count_ > config_.retry_limit) {
            enter_error(QpErrorCode::RetryExceeded);
            return;
        }
        rnr_pause_active_ = false;
        tx_psn_ = base;
    }

    void drain_control(std::vector<Packet>& out) {
        while (!control_out_.empty()) {
            out.push_back(std::move(control_out_.front()));
            control_out_.pop_front();
        }
    }

    void queue_ack(std::uint32_t acked_psn) {
        control_out_.push_back(make_ack_packet(
            acked_psn, msn_, config_.pkey, config_.remote_qp));
    }

    void queue_nak(NakCode code, std::uint32_t psn) {
        control_out_.push_back(make_nak_packet(
            code, psn, msn_, config_.pkey, config_.remote_qp));
    }

    void queue_rnr() {
        control_out_.push_back(make_rnr_packet(
            rnr_nak_index_, expected_psn_, msn_, config_.pkey,
            config_.remote_qp));
        if (rnr_nak_index_ < kRnrMaxTimerIndex) {
            rnr_nak_index_ = static_cast<std::uint8_t>(rnr_nak_index_ + 1u);
        }
    }

    void receive_at(const Packet& packet, std::uint64_t now_us) {
        now_us_ = now_us;
        if (state_ != QpState::Rtr && state_ != QpState::Rts) {
            return;
        }
        if ((packet.bth.dest_qp & 0xFFFFFFu) !=
            (config_.local_qp & 0xFFFFFFu)) {
            return;
        }

        const MessageFamily family = opcode_family(packet.bth.opcode);
        if (family == MessageFamily::Acknowledge) {
            handle_ack_nak(packet);
            return;
        }
        if (family == MessageFamily::Unknown) {
            queue_nak(NakCode::InvalidRequest, expected_psn_);
            return;
        }

        const PsnClass classification =
            psn_classify(packet.bth.psn, expected_psn_);
        if (classification == PsnClass::Future) {
            if (!seq_nak_sent_) {
                queue_nak(NakCode::PsnSequenceError, expected_psn_);
                seq_nak_sent_ = true;
            }
            return;
        }
        if (classification == PsnClass::Duplicate) {
            handle_duplicate(packet);
            return;
        }
        handle_expected(packet);
    }

    void handle_ack_nak(const Packet& packet) {
        if (!packet.has_aeth || state_ != QpState::Rts) {
            return;
        }
        if (packet.aeth.is_ack()) {
            handle_ack(psn_normalize(packet.bth.psn));
            return;
        }
        if (packet.aeth.is_rnr()) {
            handle_rnr(packet);
            return;
        }
        if (!packet.aeth.is_nak()) {
            return;
        }
        switch (packet.aeth.nak_code()) {
            case NakCode::PsnSequenceError:
                trigger_retry();
                break;
            case NakCode::RemoteAccessError:
                enter_error(QpErrorCode::RemoteAccess);
                break;
            case NakCode::RemoteOperationError:
                enter_error(QpErrorCode::UnsupportedOperation);
                break;
            case NakCode::InvalidRequest:
            case NakCode::InvalidRdRequest:
                enter_error(QpErrorCode::InvalidPacket);
                break;
        }
    }

    void handle_ack(std::uint32_t ack_psn) {
        if (psn_delta(ack_psn, sent_upto_psn_) > 0) {
            return;
        }
        if (psn_delta(ack_psn, acked_psn_) <= 0) {
            return;
        }
        acked_psn_ = ack_psn;
        if (rnr_pause_active_ &&
            psn_delta(ack_psn, rnr_resume_psn_) >= 0) {
            rnr_pause_active_ = false;
        }
        while (!send_jobs_.empty()) {
            const std::shared_ptr<SendJob>& job = send_jobs_.front();
            if (job->packets.empty()) {
                send_jobs_.pop_front();
                continue;
            }
            const std::uint32_t last = psn_add(
                job->base_psn,
                static_cast<std::uint32_t>(job->packets.size() - 1u));
            if (psn_delta(last, acked_psn_) > 0) {
                break;
            }
            complete_job(job, true, QpErrorCode::None);
            send_jobs_.pop_front();
        }
        if (psn_delta(tx_psn_, acked_psn_) <= 0) {
            tx_psn_ = psn_add(acked_psn_, 1);
        }
    }

    void handle_rnr(const Packet& packet) {
        std::uint32_t psn = psn_normalize(packet.bth.psn);
        const bool in_flight_window =
            psn_delta(psn, acked_psn_) > 0 &&
            psn_delta(psn, sent_upto_psn_) <= 0;
        if (!in_flight_window || !find_job(psn)) {
            if (!first_unacked_base(&psn)) {
                return;
            }
        }
        ++rnr_retry_count_;
        if (config_.rnr_retry_limit != 7 &&
            rnr_retry_count_ > config_.rnr_retry_limit) {
            enter_error(QpErrorCode::RnrRetryExceeded);
            return;
        }
        rnr_pause_active_ = true;
        rnr_resume_psn_ = psn;
        rnr_pause_until_us_ =
            now_us_ + rnr_timer_us(packet.aeth.timer_index());
        tx_psn_ = psn;
    }

    void complete_job(const std::shared_ptr<SendJob>& job, bool success,
                      QpErrorCode error) {
        if (job->completed) {
            return;
        }
        job->completed = true;
        if (job->counts_read_resource && read_inflight_ > 0) {
            --read_inflight_;
        }
        if (job->response_job) {
            return;
        }
        if (!success) {
            if (job->wr.op == MessageOp::Read ||
                job->wr.op == MessageOp::Atomic) {
                fail_pending(job->base_psn, error);
                return;
            }
            if (job->wr.signaled) {
                SendCompletion completion;
                completion.wr_id = job->wr.wr_id;
                completion.op = job->wr.op;
                completion.success = false;
                completion.error = error;
                send_cq_.push_back(std::move(completion));
            }
            return;
        }
        if ((job->wr.op == MessageOp::Send ||
             job->wr.op == MessageOp::Write) &&
            job->wr.signaled) {
            SendCompletion completion;
            completion.wr_id = job->wr.wr_id;
            completion.op = job->wr.op;
            send_cq_.push_back(std::move(completion));
        }
    }

    void fail_pending(std::uint32_t request_psn, QpErrorCode error) {
        for (auto it = pending_reads_.begin(); it != pending_reads_.end();) {
            if (it->request_psn == request_psn) {
                if (it->signaled) {
                    SendCompletion completion;
                    completion.wr_id = it->wr_id;
                    completion.op = MessageOp::Read;
                    completion.success = false;
                    completion.error = error;
                    send_cq_.push_back(std::move(completion));
                }
                it = pending_reads_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = pending_atomics_.begin(); it != pending_atomics_.end();) {
            if (it->request_psn == request_psn) {
                if (it->signaled) {
                    SendCompletion completion;
                    completion.wr_id = it->wr_id;
                    completion.op = MessageOp::Atomic;
                    completion.success = false;
                    completion.error = error;
                    send_cq_.push_back(std::move(completion));
                }
                it = pending_atomics_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void enter_error(QpErrorCode code) {
        if (state_ == QpState::Error) {
            return;
        }
        state_ = QpState::Error;
        error_ = code;
        while (!send_jobs_.empty()) {
            complete_job(send_jobs_.front(), false, code);
            send_jobs_.pop_front();
        }
        for (const PendingRead& pending : pending_reads_) {
            if (pending.signaled) {
                SendCompletion completion;
                completion.wr_id = pending.wr_id;
                completion.op = MessageOp::Read;
                completion.success = false;
                completion.error = code;
                send_cq_.push_back(std::move(completion));
            }
        }
        pending_reads_.clear();
        for (const PendingAtomic& pending : pending_atomics_) {
            if (pending.signaled) {
                SendCompletion completion;
                completion.wr_id = pending.wr_id;
                completion.op = MessageOp::Atomic;
                completion.success = false;
                completion.error = code;
                send_cq_.push_back(std::move(completion));
            }
        }
        pending_atomics_.clear();
        recv_queue_.clear();
        read_inflight_ = 0;
        reassembler_.reset();
    }

    void handle_expected(const Packet& packet) {
        switch (opcode_family(packet.bth.opcode)) {
            case MessageFamily::Send:
            case MessageFamily::Write:
                handle_data(packet);
                break;
            case MessageFamily::ReadRequest:
                handle_read_request(packet);
                break;
            case MessageFamily::ReadResponse:
                handle_read_response(packet);
                break;
            case MessageFamily::Atomic:
                if (packet.bth.opcode == kOpAtomicAck) {
                    handle_atomic_ack(packet);
                } else {
                    handle_atomic_request(packet);
                }
                break;
            case MessageFamily::Acknowledge:
            case MessageFamily::Unknown:
                break;
        }
    }

    void advance_expected(std::uint32_t received_psn) {
        expected_psn_ = psn_add(received_psn, 1);
        seq_nak_sent_ = false;
    }

    void handle_data(const Packet& packet) {
        const MessageFamily family = opcode_family(packet.bth.opcode);
        const PacketKind kind = opcode_kind(packet.bth.opcode);
        const bool starts_message =
            kind == PacketKind::First || kind == PacketKind::Only ||
            kind == PacketKind::OnlyWithImmediate;

        if (!reassembler_.active() && starts_message) {
            if (family == MessageFamily::Send && recv_queue_.empty()) {
                queue_rnr();
                return;
            }
            if (family == MessageFamily::Write &&
                (!packet.has_reth || memory_ == nullptr)) {
                queue_nak(NakCode::RemoteAccessError, packet.bth.psn);
                return;
            }
            if (family == MessageFamily::Write && memory_ != nullptr &&
                memory_->rkey() != 0 && packet.reth.rkey != memory_->rkey()) {
                queue_nak(NakCode::RemoteAccessError, packet.bth.psn);
                return;
            }
        }

        const ReassemblyStatus status = reassembler_.accept(packet);
        switch (status) {
            case ReassemblyStatus::FirstAccepted:
            case ReassemblyStatus::MiddleAccepted:
                advance_expected(packet.bth.psn);
                rnr_nak_index_ = 0;
                if (packet.bth.ack_req || config_.ack_every_packet) {
                    queue_ack(psn_sub(expected_psn_, 1));
                }
                return;
            case ReassemblyStatus::Completed:
                advance_expected(packet.bth.psn);
                rnr_nak_index_ = 0;
                finish_inbound_data(packet, family,
                                    reassembler_.start_psn());
                return;
            case ReassemblyStatus::LengthMismatch:
            case ReassemblyStatus::UnexpectedPacket:
            case ReassemblyStatus::TooLarge:
                enter_error(QpErrorCode::MalformedReassembly);
                return;
        }
    }

    void finish_inbound_data(const Packet& packet, MessageFamily family,
                             std::uint32_t start_psn) {
        const std::uint32_t last_psn = packet.bth.psn;
        const std::vector<std::uint8_t> data = reassembler_.data();
        const Reth reth = reassembler_.reth();
        const bool has_reth = reassembler_.has_reth();
        const bool has_imm = packet.has_imm;
        const std::uint32_t immediate = packet.immediate;

        if (family == MessageFamily::Send) {
            deliver_send(data, has_imm, immediate);
        } else if (family == MessageFamily::Write) {
            if (!has_reth || memory_ == nullptr ||
                (memory_->rkey() != 0 && reth.rkey != memory_->rkey()) ||
                !memory_->write(reth.virtual_address, data.data(),
                                data.size())) {
                enter_error(QpErrorCode::RemoteAccess);
                return;
            }
        }

        CachedMessage cached;
        cached.start_psn = start_psn;
        cached.packet_count = static_cast<std::uint32_t>(
            psn_delta(last_psn, start_psn) + 1);
        cached.family = family;
        remember(std::move(cached));

        msn_ = psn_normalize(msn_ + 1u);
        queue_ack(last_psn);
        reassembler_.reset();
    }

    void deliver_send(const std::vector<std::uint8_t>& data, bool has_imm,
                      std::uint32_t immediate) {
        if (recv_queue_.empty()) {
            enter_error(QpErrorCode::LocalLength);
            return;
        }
        const RecvRequest request = recv_queue_.front();
        recv_queue_.pop_front();
        RecvCompletion completion;
        completion.wr_id = request.wr_id;
        completion.op = MessageOp::Send;
        completion.data = data;
        completion.has_imm = has_imm;
        completion.immediate = immediate;
        if (data.size() > request.capacity) {
            completion.success = false;
            completion.error = QpErrorCode::LocalLength;
        }
        recv_cq_.push_back(std::move(completion));
    }

    void handle_read_request(const Packet& packet) {
        if (!packet.has_reth) {
            queue_nak(NakCode::InvalidRequest, packet.bth.psn);
            return;
        }
        if (read_inflight_ >= config_.max_read_jobs) {
            queue_rnr();
            return;
        }
        if (memory_ == nullptr ||
            (memory_->rkey() != 0 && packet.reth.rkey != memory_->rkey())) {
            queue_nak(NakCode::RemoteAccessError, packet.bth.psn);
            return;
        }
        if (static_cast<std::size_t>(packet.reth.length) >
            config_.max_message_bytes) {
            queue_nak(NakCode::InvalidRdRequest, packet.bth.psn);
            return;
        }
        std::vector<std::uint8_t> data(
            static_cast<std::size_t>(packet.reth.length));
        if (!memory_->read(packet.reth.virtual_address, data.data(),
                           data.size())) {
            queue_nak(NakCode::RemoteAccessError, packet.bth.psn);
            return;
        }

        advance_expected(packet.bth.psn);
        rnr_nak_index_ = 0;
        msn_ = psn_normalize(msn_ + 1u);

        SegmentedMessage segmented = segment_read_response(
            data, send_psn_, config_.mtu, config_.pkey, config_.remote_qp);
        CachedMessage cached;
        cached.start_psn = packet.bth.psn;
        cached.packet_count = 1;
        cached.family = MessageFamily::ReadRequest;
        cached.response_packets = segmented.packets;
        remember(std::move(cached));
        enqueue_response(std::move(segmented.packets), true);
    }

    void handle_read_response(const Packet& packet) {
        if (pending_reads_.empty()) {
            queue_nak(NakCode::InvalidRequest, packet.bth.psn);
            return;
        }
        const ReassemblyStatus status = reassembler_.accept(packet);
        switch (status) {
            case ReassemblyStatus::FirstAccepted:
            case ReassemblyStatus::MiddleAccepted:
                advance_expected(packet.bth.psn);
                rnr_nak_index_ = 0;
                if (packet.bth.ack_req || config_.ack_every_packet) {
                    queue_ack(psn_sub(expected_psn_, 1));
                }
                return;
            case ReassemblyStatus::Completed: {
                advance_expected(packet.bth.psn);
                rnr_nak_index_ = 0;
                const std::vector<std::uint8_t> data = reassembler_.data();
                reassembler_.reset();

                const PendingRead pending = pending_reads_.front();
                pending_reads_.pop_front();
                on_ack(pending.request_psn);

                if (pending.signaled) {
                    SendCompletion completion;
                    completion.wr_id = pending.wr_id;
                    completion.op = MessageOp::Read;
                    completion.result = data;
                    if (data.size() != pending.length) {
                        completion.success = false;
                        completion.error = QpErrorCode::LocalLength;
                    }
                    send_cq_.push_back(std::move(completion));
                }
                queue_ack(packet.bth.psn);
                return;
            }
            case ReassemblyStatus::LengthMismatch:
            case ReassemblyStatus::UnexpectedPacket:
            case ReassemblyStatus::TooLarge:
                enter_error(QpErrorCode::MalformedReassembly);
                return;
        }
    }

    void handle_atomic_request(const Packet& packet) {
        if (!packet.has_reth || !packet.has_atomic) {
            queue_nak(NakCode::InvalidRequest, packet.bth.psn);
            return;
        }
        if (packet.reth.length != 8) {
            queue_nak(NakCode::InvalidRequest, packet.bth.psn);
            return;
        }
        if (memory_ == nullptr ||
            (memory_->rkey() != 0 && packet.reth.rkey != memory_->rkey())) {
            queue_nak(NakCode::RemoteAccessError, packet.bth.psn);
            return;
        }

        std::uint64_t original = 0;
        bool ok = false;
        if (packet.bth.opcode == kOpAtomicFetchAdd) {
            ok = memory_->fetch_add(packet.reth.virtual_address,
                                    packet.atomic_operand_a, &original);
        } else {
            ok = memory_->compare_swap(
                packet.reth.virtual_address, packet.atomic_operand_a,
                packet.atomic_operand_b, &original);
        }
        if (!ok) {
            queue_nak(NakCode::RemoteAccessError, packet.bth.psn);
            return;
        }

        advance_expected(packet.bth.psn);
        rnr_nak_index_ = 0;
        msn_ = psn_normalize(msn_ + 1u);

        Packet ack = make_atomic_ack(original, send_psn_, config_.pkey,
                                     config_.remote_qp);
        CachedMessage cached;
        cached.start_psn = packet.bth.psn;
        cached.packet_count = 1;
        cached.family = MessageFamily::Atomic;
        cached.response_packets.push_back(ack);
        remember(std::move(cached));
        enqueue_response({ack}, false);
    }

    void handle_atomic_ack(const Packet& packet) {
        if (pending_atomics_.empty() || packet.payload.size() != 8) {
            queue_nak(NakCode::InvalidRequest, packet.bth.psn);
            return;
        }
        advance_expected(packet.bth.psn);
        rnr_nak_index_ = 0;

        const PendingAtomic pending = pending_atomics_.front();
        pending_atomics_.pop_front();
        on_ack(pending.request_psn);

        if (pending.signaled) {
            SendCompletion completion;
            completion.wr_id = pending.wr_id;
            completion.op = MessageOp::Atomic;
            completion.result = packet.payload;
            completion.atomic_result =
                detail::load_be64(packet.payload.data());
            send_cq_.push_back(std::move(completion));
        }
        queue_ack(packet.bth.psn);
    }

    void handle_duplicate(const Packet& packet) {
        const MessageFamily family = opcode_family(packet.bth.opcode);
        if (family == MessageFamily::Send ||
            family == MessageFamily::Write) {
            queue_ack(psn_sub(expected_psn_, 1));
            return;
        }
        if (family == MessageFamily::ReadResponse ||
            packet.bth.opcode == kOpAtomicAck) {
            queue_ack(psn_sub(expected_psn_, 1));
            return;
        }

        const CachedMessage* cached = find_cached(packet.bth.psn);
        if (family == MessageFamily::ReadRequest) {
            if (cached != nullptr &&
                cached->family == MessageFamily::ReadRequest) {
                replay(cached->response_packets);
            }
            return;
        }
        if (family == MessageFamily::Atomic) {
            if (cached != nullptr &&
                cached->family == MessageFamily::Atomic) {
                replay(cached->response_packets);
            }
            return;
        }
        queue_ack(psn_sub(expected_psn_, 1));
    }

    void replay(const std::vector<Packet>& packets) {
        for (const Packet& packet : packets) {
            control_out_.push_back(packet);
        }
    }

    const CachedMessage* find_cached(std::uint32_t psn) const {
        for (auto it = cache_.rbegin(); it != cache_.rend(); ++it) {
            const std::int32_t offset = psn_delta(psn, it->start_psn);
            if (offset >= 0 &&
                static_cast<std::uint32_t>(offset) < it->packet_count) {
                return &*it;
            }
        }
        return nullptr;
    }

    void remember(CachedMessage message) {
        cache_.push_back(std::move(message));
        while (cache_.size() > config_.duplicate_cache_messages) {
            cache_.pop_front();
        }
    }

    void on_ack(std::uint32_t ack_psn) {
        handle_ack(psn_normalize(ack_psn));
    }

    QpConfig config_;
    MemoryRegion* memory_ = nullptr;
    MessageReassembler reassembler_;

    QpState state_ = QpState::Reset;
    QpErrorCode error_ = QpErrorCode::None;

    std::uint32_t send_psn_ = 0;
    std::uint32_t acked_psn_ = 0;
    std::uint32_t tx_psn_ = 0;
    std::uint32_t sent_upto_psn_ = 0;
    std::uint32_t expected_psn_ = 0;
    std::uint32_t msn_ = 0;

    std::uint32_t retry_count_ = 0;
    std::uint32_t rnr_retry_count_ = 0;
    std::uint32_t read_inflight_ = 0;

    std::uint8_t rnr_nak_index_ = 0;
    bool seq_nak_sent_ = false;
    bool rnr_pause_active_ = false;
    std::uint64_t rnr_pause_until_us_ = 0;
    std::uint32_t rnr_resume_psn_ = 0;
    std::uint64_t now_us_ = 0;

    std::deque<std::shared_ptr<SendJob>> send_jobs_;
    std::deque<RecvRequest> recv_queue_;
    std::deque<SendCompletion> send_cq_;
    std::deque<RecvCompletion> recv_cq_;
    std::deque<Packet> control_out_;
    std::deque<CachedMessage> cache_;
    std::deque<PendingRead> pending_reads_;
    std::deque<PendingAtomic> pending_atomics_;
};

}  // namespace ibrc

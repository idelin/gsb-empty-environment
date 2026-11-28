#include "uringcore/ring.hpp"

#include <limits>
#include <stdexcept>
#include <utility>

namespace uringcore {

namespace {

template <typename T>
void take_front(std::deque<T>& queue, T& value) {
    value = std::move(queue.front());
    queue.pop_front();
    return;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* ManualBackend                                                             */
/* ------------------------------------------------------------------------- */

void ManualBackend::start(const Op& op, Completion done) {
    pending_.emplace(op.token, Pending{op, std::move(done)});
}

bool ManualBackend::cancel(uint64_t token) {
    return pending_.erase(token) != 0;
}

bool ManualBackend::complete(uint64_t token, int32_t result) {
    auto it = pending_.find(token);
    if (it == pending_.end()) {
        return false;
    }

    Pending pending = std::move(it->second);
    pending_.erase(it);
    pending.done(token, result);
    return true;
}

bool ManualBackend::complete_user_data(uint64_t user_data, int32_t result) {
    for (auto it = pending_.begin(); it != pending_.end(); ++it) {
        if (it->second.op.sqe.user_data == user_data) {
            const uint64_t token = it->first;
            Pending pending = std::move(it->second);
            pending_.erase(it);
            pending.done(token, result);
            return true;
        }
    }
    return false;
}

const ManualBackend::Op* ManualBackend::find_user_data(uint64_t user_data) const {
    for (const auto& item : pending_) {
        if (item.second.op.sqe.user_data == user_data) {
            return &item.second.op;
        }
    }
    return nullptr;
}

std::size_t ManualBackend::pending_count() const {
    return pending_.size();
}

void ManualBackend::clear() {
    pending_.clear();
}

/* ------------------------------------------------------------------------- */
/* Ring: construction and small helpers                                      */
/* ------------------------------------------------------------------------- */

Ring::Ring(RingConfig config, Backend* backend)
    : sq_entries_(config.sq_entries),
      sq_mask_(config.sq_entries - 1u),
      sq_head_(config.initial_sq_head),
      sq_tail_(config.initial_sq_tail),
      cq_entries_(config.cq_entries),
      cq_mask_(config.cq_entries - 1u),
      cq_head_(config.initial_cq_head),
      cq_tail_(config.initial_cq_tail),
      backend_(backend) {
    if (!is_power_of_two(config.sq_entries) ||
        !is_power_of_two(config.cq_entries)) {
        throw std::invalid_argument(
            "uringcore::Ring requires power-of-two SQ and CQ sizes");
    }

    const uint32_t initial_sq_used = config.initial_sq_tail - config.initial_sq_head;
    const uint32_t initial_cq_used = config.initial_cq_tail - config.initial_cq_head;
    if (initial_sq_used > sq_entries_ || initial_cq_used > cq_entries_) {
        throw std::invalid_argument(
            "uringcore::Ring initial ring occupancy exceeds capacity");
    }

    sq_ring_.resize(static_cast<std::size_t>(sq_entries_));
    cq_ring_.resize(static_cast<std::size_t>(cq_entries_));
}

Ring::~Ring() = default;

bool Ring::is_power_of_two(uint32_t value) {
    return value != 0u && (value & (value - 1u)) == 0u;
}

bool Ring::has_outgoing_link(const SQE& sqe) {
    return (sqe.flags & (IOSQE_IO_LINK | IOSQE_IO_HARDLINK)) != 0u;
}

bool Ring::is_link_timeout(const SQE& sqe) {
    return sqe.opcode == IORING_OP_LINK_TIMEOUT;
}

bool Ring::is_data_op(const SQE& sqe) {
    return sqe.opcode == IORING_OP_READ || sqe.opcode == IORING_OP_WRITE;
}

bool Ring::is_failure(const Request& request) {
    if (request.result < 0) {
        return true;
    }
    if (!is_data_op(request.sqe)) {
        return false;
    }

    const int64_t requested = static_cast<int64_t>(request.sqe.len);
    return static_cast<int64_t>(request.result) < requested;
}

uint64_t Ring::saturating_add(uint64_t lhs, uint64_t rhs) {
    if (rhs > std::numeric_limits<uint64_t>::max() - lhs) {
        return std::numeric_limits<uint64_t>::max();
    }
    return lhs + rhs;
}

Ring::Request& Ring::request_at(std::size_t index) {
    return *requests_[index];
}

const Ring::Request& Ring::request_at(std::size_t index) const {
    return *requests_[index];
}

/* ------------------------------------------------------------------------- */
/* Ring: submission side                                                    */
/* ------------------------------------------------------------------------- */

SQE* Ring::get_sqe() {
    if ((sq_tail_ - sq_head_) >= sq_entries_) {
        return nullptr;
    }

    SQE* sqe = &sq_ring_[static_cast<std::size_t>(sq_tail_ & sq_mask_)];
    *sqe = SQE{};
    ++sq_tail_;
    return sqe;
}

bool Ring::push_sqe(const SQE& sqe) {
    SQE* slot = get_sqe();
    if (slot == nullptr) {
        return false;
    }
    *slot = sqe;
    return true;
}

std::size_t Ring::add_request(const SQE& sqe) {
    const std::size_t index = requests_.size();
    std::unique_ptr<Request> request(new Request());
    request->sqe = sqe;
    request->token = static_cast<uint64_t>(index) + 1u;
    request->link_prev = last_link_tail_;
    request->link_hard = (sqe.flags & IOSQE_IO_HARDLINK) != 0u;

    requests_.push_back(std::move(request));
    ++stats_.submissions;

    if (last_link_tail_ >= 0) {
        Request& predecessor = request_at(static_cast<std::size_t>(last_link_tail_));
        predecessor.link_next = static_cast<int64_t>(index);
        reconcile_late_successor(static_cast<std::size_t>(last_link_tail_));
    }

    last_link_tail_ = has_outgoing_link(sqe) ? static_cast<int64_t>(index) : -1;
    return index;
}

std::size_t Ring::submit() {
    const bool was_pumping = pumping_;
    pumping_ = true;

    std::size_t consumed = 0;
    while (sq_head_ != sq_tail_) {
        const SQE sqe = sq_ring_[static_cast<std::size_t>(sq_head_ & sq_mask_)];
        ++sq_head_;
        (void)add_request(sqe);
        ++consumed;
    }

    pumping_ = was_pumping;
    if (consumed != 0u) {
        pump();
    }
    return consumed;
}

std::size_t Ring::sq_pending() const {
    return static_cast<std::size_t>(sq_tail_ - sq_head_);
}

std::size_t Ring::sq_space_left() const {
    return static_cast<std::size_t>(sq_entries_ - (sq_tail_ - sq_head_));
}

/* ------------------------------------------------------------------------- */
/* Ring: completion side and overflow list                                  */
/* ------------------------------------------------------------------------- */

void Ring::post_cqe(const CQE& cqe) {
    if ((cq_tail_ - cq_head_) < cq_entries_) {
        cq_ring_[static_cast<std::size_t>(cq_tail_ & cq_mask_)] = cqe;
        ++cq_tail_;
        return;
    }

    overflow_.push_back(cqe);
    sq_flags_ |= IORING_SQ_CQ_OVERFLOW;
    ++stats_.cq_overflows;
}

std::size_t Ring::drain_overflow() {
    std::size_t moved = 0;
    while (!overflow_.empty() && (cq_tail_ - cq_head_) < cq_entries_) {
        CQE cqe{};
        take_front(overflow_, cqe);
        cq_ring_[static_cast<std::size_t>(cq_tail_ & cq_mask_)] = cqe;
        ++cq_tail_;
        ++moved;
    }

    if (overflow_.empty()) {
        sq_flags_ &= ~IORING_SQ_CQ_OVERFLOW;
    }
    return moved;
}

bool Ring::cq_ready() const {
    return (cq_tail_ - cq_head_) != 0u;
}

std::size_t Ring::cq_ready_count() const {
    return static_cast<std::size_t>(cq_tail_ - cq_head_);
}

std::size_t Ring::cq_total_ready() const {
    return cq_ready_count() + overflow_.size();
}

const CQE* Ring::peek_cqe() {
    if ((cq_tail_ - cq_head_) == 0u && !overflow_.empty()) {
        (void)drain_overflow();
    }
    if ((cq_tail_ - cq_head_) == 0u) {
        return nullptr;
    }
    return &cq_ring_[static_cast<std::size_t>(cq_head_ & cq_mask_)];
}

bool Ring::cqe_seen() {
    if ((cq_tail_ - cq_head_) == 0u) {
        (void)drain_overflow();
    }
    if ((cq_tail_ - cq_head_) == 0u) {
        return false;
    }

    ++cq_head_;
    (void)drain_overflow();
    return true;
}

bool Ring::cqe_seen(const CQE* cqe) {
    if (cqe == nullptr) {
        return false;
    }
    return cqe_seen();
}

/* ------------------------------------------------------------------------- */
/* Ring: fixed buffers                                                      */
/* ------------------------------------------------------------------------- */

int Ring::register_buffers(std::vector<FixedBuffer> buffers) {
    for (const FixedBuffer& buffer : buffers) {
        if (buffer.size != 0u && buffer.data == nullptr) {
            return errors::kInvalid;
        }
    }

    fixed_buffers_ = std::move(buffers);
    return 0;
}

void Ring::unregister_buffers() {
    fixed_buffers_.clear();
}

int Ring::validate_fixed_buffer(const SQE& sqe, BufferView* view) const {
    if (!is_data_op(sqe)) {
        *view = BufferView{};
        return 0;
    }
    if (static_cast<std::size_t>(sqe.buf_index) >= fixed_buffers_.size()) {
        return errors::kFault;
    }

    const FixedBuffer& buffer =
        fixed_buffers_[static_cast<std::size_t>(sqe.buf_index)];
    const std::size_t offset = static_cast<std::size_t>(sqe.buf_offset);
    const std::size_t length = static_cast<std::size_t>(sqe.len);

    if (offset > buffer.size || length > (buffer.size - offset)) {
        return errors::kFault;
    }

    view->data = length == 0u ? nullptr : buffer.data + offset;
    view->size = length;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Ring: timing and request progression                                     */
/* ------------------------------------------------------------------------- */

void Ring::advance_time(uint64_t delta_ms) {
    now_ms_ = saturating_add(now_ms_, delta_ms);
    pump();
}

void Ring::poll() {
    pump();
}

bool Ring::complete(uint64_t user_data, int32_t result) {
    for (std::size_t index = 0; index < requests_.size(); ++index) {
        Request& request = request_at(index);
        if (request.sqe.user_data == user_data &&
            request.state == RequestState::InFlight && !request.completed) {
            return complete_token(request.token, result);
        }
    }
    return false;
}

bool Ring::complete_token(uint64_t token, int32_t result) {
    if (token == 0u || token > static_cast<uint64_t>(requests_.size())) {
        return false;
    }

    const std::size_t index = static_cast<std::size_t>(token - 1u);
    Request& request = request_at(index);
    if (request.completed || request.state != RequestState::InFlight) {
        return false;
    }

    if (request.in_backend && backend_ != nullptr) {
        (void)backend_->cancel(token);
    }
    request.in_backend = false;
    finish_request(index, result, FinishMode::Normal);
    return true;
}

void Ring::on_backend_completion(uint64_t token, int32_t result) {
    if (token == 0u || token > static_cast<uint64_t>(requests_.size())) {
        return;
    }

    const std::size_t index = static_cast<std::size_t>(token - 1u);
    Request& request = request_at(index);
    if (request.completed || request.state != RequestState::InFlight) {
        return;
    }

    request.in_backend = false;
    finish_request(index, result, FinishMode::Normal);
}

void Ring::arm_linked_timeout(std::size_t pred_index) {
    Request& predecessor = request_at(pred_index);
    if (predecessor.link_next < 0) {
        return;
    }

    const std::size_t timeout_index =
        static_cast<std::size_t>(predecessor.link_next);
    Request& timeout = request_at(timeout_index);
    if (timeout.completed || timeout.timeout_armed ||
        !is_link_timeout(timeout.sqe)) {
        return;
    }

    timeout.timeout_armed = true;
    timeout.timeout_target = static_cast<int64_t>(pred_index);
    timeout.timeout_deadline =
        saturating_add(now_ms_, static_cast<uint64_t>(timeout.sqe.timeout_ms));
}

void Ring::reconcile_late_successor(std::size_t pred_index) {
    Request& predecessor = request_at(pred_index);
    if (predecessor.link_next < 0) {
        return;
    }

    const std::size_t next_index =
        static_cast<std::size_t>(predecessor.link_next);
    Request& next = request_at(next_index);
    if (next.completed) {
        return;
    }

    if (is_link_timeout(next.sqe)) {
        if (predecessor.completed) {
            if (!predecessor.link_hard && is_failure(predecessor)) {
                cancel_remainder(next_index);
            } else {
                cancel_timeout_early(next_index);
            }
        } else if (predecessor.state == RequestState::InFlight) {
            arm_linked_timeout(pred_index);
        }
        return;
    }

    if (predecessor.completed && !predecessor.link_hard &&
        is_failure(predecessor)) {
        cancel_remainder(next_index);
    }
}

bool Ring::drain_barrier_satisfied(std::size_t index) const {
    for (std::size_t earlier = 0; earlier < index; ++earlier) {
        const Request& request = request_at(earlier);
        if (!request.completed || !request.cqe_posted) {
            return false;
        }
    }
    return true;
}

bool Ring::earlier_drain_cleared(std::size_t index) const {
    for (std::size_t earlier = 0; earlier < index; ++earlier) {
        const Request& request = request_at(earlier);
        if ((request.sqe.flags & IOSQE_IO_DRAIN) != 0u &&
            (!request.completed || !request.cqe_posted)) {
            return false;
        }
    }
    return true;
}

bool Ring::can_start(const Request& request, std::size_t index) const {
    if (request.completed || request.started) {
        return false;
    }
    if (is_link_timeout(request.sqe)) {
        return false;
    }

    if (!earlier_drain_cleared(index)) {
        return false;
    }

    if (request.link_prev >= 0) {
        const Request& predecessor =
            request_at(static_cast<std::size_t>(request.link_prev));
        if (!predecessor.completed) {
            return false;
        }
        if (!predecessor.link_hard && is_failure(predecessor)) {
            return false;
        }
    }

    if ((request.sqe.flags & IOSQE_IO_DRAIN) != 0u &&
        !drain_barrier_satisfied(index)) {
        return false;
    }

    return true;
}

void Ring::start_request(std::size_t index) {
    Request& request = request_at(index);
    if (request.completed || request.started) {
        return;
    }

    request.started = true;
    request.state = RequestState::InFlight;
    arm_linked_timeout(index);

    switch (request.sqe.opcode) {
        case IORING_OP_NOP:
            finish_request(index, 0, FinishMode::Normal);
            return;

        case IORING_OP_READ:
        case IORING_OP_WRITE: {
            BufferView view{};
            const int validation = validate_fixed_buffer(request.sqe, &view);
            if (validation < 0) {
                finish_request(index, validation, FinishMode::Normal);
                return;
            }

            if (backend_ == nullptr) {
                return;
            }

            request.in_backend = true;
            Backend::Op op{request.token, request.sqe, view};
            backend_->start(
                op, [this](uint64_t token, int32_t result) {
                    on_backend_completion(token, result);
                });
            return;
        }

        case IORING_OP_ASYNC_CANCEL:
            execute_async_cancel(index);
            return;

        case IORING_OP_LINK_TIMEOUT:
            finish_request(index, errors::kInvalid, FinishMode::Normal);
            return;

        case IORING_OP_TIMEOUT:
        default:
            finish_request(index, errors::kInvalid, FinishMode::Normal);
            return;
    }
}

bool Ring::lookup_cancel_target(uint64_t user_data, std::size_t self_index,
                                std::size_t* target_index,
                                bool* found_completed) const {
    bool any_match = false;
    for (std::size_t index = 0; index < requests_.size(); ++index) {
        if (index == self_index) {
            continue;
        }
        const Request& request = request_at(index);
        if (request.sqe.user_data != user_data) {
            continue;
        }

        any_match = true;
        if (!request.completed) {
            *target_index = index;
            *found_completed = false;
            return true;
        }
    }

    *found_completed = any_match;
    return false;
}

void Ring::execute_async_cancel(std::size_t index) {
    Request& cancel_request = request_at(index);
    const uint64_t target_user_data = cancel_request.sqe.cancel_user_data;

    std::size_t target_index = 0;
    bool found_completed = false;
    if (!lookup_cancel_target(target_user_data, index, &target_index,
                              &found_completed)) {
        finish_request(index,
                       found_completed ? errors::kAlready : errors::kNoEntry,
                       FinishMode::Normal);
        return;
    }

    Request& target = request_at(target_index);
    if (target.state == RequestState::InFlight && target.in_backend &&
        backend_ != nullptr) {
        if (!backend_->cancel(target.token)) {
            finish_request(index, errors::kAlready, FinishMode::Normal);
            return;
        }
    }

    target.in_backend = false;
    finish_request(target_index, errors::kCanceled, FinishMode::Normal);
    ++stats_.cancelations;
    finish_request(index, 0, FinishMode::Normal);
}

/* ------------------------------------------------------------------------- */
/* Ring: completion propagation                                             */
/* ------------------------------------------------------------------------- */

bool Ring::emit_cqe_if_needed(std::size_t index) {
    Request& request = request_at(index);
    if (request.cqe_posted) {
        return false;
    }

    CQE cqe{};
    cqe.user_data = request.sqe.user_data;
    cqe.res = request.result;
    cqe.flags = 0;
    post_cqe(cqe);

    request.cqe_posted = true;
    ++stats_.completions;
    return true;
}

void Ring::finish_request(std::size_t index, int32_t result,
                          FinishMode mode) {
    Request& request = request_at(index);
    if (request.completed) {
        return;
    }

    request.completed = true;
    request.state = RequestState::Completed;
    request.result = result;
    if (request.timeout_armed) {
        request.timeout_armed = false;
    }
    (void)emit_cqe_if_needed(index);

    if (mode == FinishMode::Normal && request.link_next >= 0) {
        const std::size_t next_index =
            static_cast<std::size_t>(request.link_next);
        Request& next = request_at(next_index);
        if (!next.completed) {
            if (is_link_timeout(next.sqe)) {
                if (!request.link_hard && is_failure(request)) {
                    cancel_remainder(next_index);
                } else {
                    cancel_timeout_early(next_index);
                }
            } else if (!request.link_hard && is_failure(request)) {
                cancel_remainder(next_index);
            }
        }
    }

    request_pump();
}

void Ring::cancel_remainder(std::size_t first_index) {
    const bool was_pumping = pumping_;
    pumping_ = true;

    int64_t cursor = static_cast<int64_t>(first_index);
    while (cursor >= 0) {
        const std::size_t index = static_cast<std::size_t>(cursor);
        if (index >= requests_.size()) {
            break;
        }

        Request& request = request_at(index);
        const int64_t next = request.link_next;
        if (!request.completed) {
            if (request.in_backend && backend_ != nullptr) {
                (void)backend_->cancel(request.token);
            }
            request.in_backend = false;
            request.timeout_armed = false;
            finish_request(index, errors::kCanceled,
                           FinishMode::NoLinkPropagation);
            ++stats_.cancelations;
        }
        cursor = next;
    }

    pumping_ = was_pumping;
    if (!was_pumping) {
        pump();
    }
}

void Ring::cancel_timeout_early(std::size_t timeout_index) {
    Request& timeout = request_at(timeout_index);
    if (timeout.completed || !is_link_timeout(timeout.sqe)) {
        return;
    }

    timeout.timeout_armed = false;
    finish_request(timeout_index, errors::kCanceled, FinishMode::Normal);
    ++stats_.cancelations;
}

bool Ring::fire_timeout(std::size_t timeout_index) {
    Request& timeout = request_at(timeout_index);
    if (timeout.completed || !timeout.timeout_armed ||
        !is_link_timeout(timeout.sqe)) {
        return false;
    }

    timeout.timeout_armed = false;
    timeout.timeout_fired = true;

    const int64_t target = timeout.timeout_target;
    if (target >= 0) {
        const std::size_t target_index = static_cast<std::size_t>(target);
        Request& target_request = request_at(target_index);
        if (!target_request.completed) {
            if (target_request.in_backend && backend_ != nullptr) {
                (void)backend_->cancel(target_request.token);
            }
            target_request.in_backend = false;
            finish_request(target_index, errors::kCanceled,
                           FinishMode::NoLinkPropagation);
            ++stats_.cancelations;
        }
    }

    finish_request(timeout_index, errors::kTimedOut, FinishMode::Normal);
    return true;
}

void Ring::fire_expired_timeouts() {
    bool progress = true;
    while (progress) {
        progress = false;
        for (std::size_t index = 0; index < requests_.size(); ++index) {
            Request& request = request_at(index);
            if (request.completed || !request.timeout_armed ||
                !is_link_timeout(request.sqe)) {
                continue;
            }
            if (request.timeout_deadline > now_ms_) {
                continue;
            }

            if (request.timeout_target >= 0) {
                const Request& target = request_at(
                    static_cast<std::size_t>(request.timeout_target));
                if (target.completed) {
                    cancel_timeout_early(index);
                    progress = true;
                    continue;
                }
            }

            if (fire_timeout(index)) {
                progress = true;
            }
        }
    }
}

void Ring::pump() {
    if (pumping_) {
        return;
    }

    pumping_ = true;
    bool progress = true;
    while (progress) {
        progress = false;
        fire_expired_timeouts();

        for (std::size_t index = 0; index < requests_.size(); ++index) {
            Request& request = request_at(index);
            if (request.completed || request.started) {
                continue;
            }

            if (is_link_timeout(request.sqe)) {
                if (request.link_prev < 0) {
                    finish_request(index, errors::kInvalid, FinishMode::Normal);
                    progress = true;
                    continue;
                }

                if (!request.timeout_armed && !request.timeout_fired) {
                    const Request& predecessor = request_at(
                        static_cast<std::size_t>(request.link_prev));
                    if (predecessor.completed) {
                        if (!predecessor.link_hard &&
                            is_failure(predecessor)) {
                            cancel_remainder(index);
                        } else {
                            cancel_timeout_early(index);
                        }
                        progress = true;
                    }
                }
                continue;
            }

            if (request.link_prev >= 0) {
                const Request& predecessor = request_at(
                    static_cast<std::size_t>(request.link_prev));
                if (predecessor.completed && !predecessor.link_hard &&
                    is_failure(predecessor)) {
                    cancel_remainder(index);
                    progress = true;
                    continue;
                }
            }

            if (can_start(request, index)) {
                start_request(index);
                progress = true;
            }
        }
    }
    pumping_ = false;
}

void Ring::request_pump() {
    if (!pumping_) {
        pump();
    }
}

}  // namespace uringcore

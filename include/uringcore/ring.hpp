#ifndef URINGCORE_RING_HPP
#define URINGCORE_RING_HPP

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace uringcore {

/*
 * Negative result codes follow Linux errno values.  They are kept in a
 * namespace so that including <cerrno> cannot turn the names into macros.
 */
namespace errors {
constexpr int32_t kPermission = -1;
constexpr int32_t kNoEntry = -2;
constexpr int32_t kIo = -5;
constexpr int32_t kBadFd = -9;
constexpr int32_t kAgain = -11;
constexpr int32_t kNoMemory = -12;
constexpr int32_t kFault = -14;
constexpr int32_t kBusy = -16;
constexpr int32_t kInvalid = -22;
constexpr int32_t kTimedOut = -62;
constexpr int32_t kAlready = -114;
constexpr int32_t kCanceled = -125;
}  // namespace errors

/* io_uring SQE flag values (the bits are deliberately Linux-compatible). */
inline constexpr uint8_t IOSQE_IO_LINK = 1u << 2;
inline constexpr uint8_t IOSQE_IO_HARDLINK = 1u << 3;
inline constexpr uint8_t IOSQE_IO_DRAIN = 1u << 1;

/* SQ ring flag set while one or more CQEs live in the overflow list. */
inline constexpr uint32_t IORING_SQ_CQ_OVERFLOW = 1u << 1;

/*
 * A deliberately small operation set.  READ and WRITE address a registered
 * fixed buffer; NOP, ASYNC_CANCEL and LINK_TIMEOUT are control operations.
 */
enum Opcode : uint8_t {
    IORING_OP_NOP = 0,
    IORING_OP_READ = 1,
    IORING_OP_WRITE = 2,
    IORING_OP_ASYNC_CANCEL = 3,
    IORING_OP_LINK_TIMEOUT = 4,
    IORING_OP_TIMEOUT = 5
};

struct SQE {
    uint8_t opcode = IORING_OP_NOP;
    uint8_t flags = 0;
    uint16_t buf_index = 0;
    uint64_t user_data = 0;
    uint32_t len = 0;
    uint32_t buf_offset = 0;
    int32_t fd = -1;
    uint64_t offset = 0;
    uint64_t addr = 0;
    uint64_t cancel_user_data = 0;
    uint32_t timeout_ms = 0;
};

struct CQE {
    uint64_t user_data;
    int32_t res;
    uint32_t flags;
};

struct FixedBuffer {
    uint8_t* data = nullptr;
    std::size_t size = 0;
};

struct BufferView {
    uint8_t* data = nullptr;
    std::size_t size = 0;
};

struct RingConfig {
    uint32_t sq_entries = 64;
    uint32_t cq_entries = 128;

    /*
     * The initial indices are primarily useful for wrap-around tests and for
     * embedding the ring in a pre-negotiated shared-memory layout.  They are
     * unsigned 32-bit ring positions, not array indices.
     */
    uint32_t initial_sq_head = 0;
    uint32_t initial_sq_tail = 0;
    uint32_t initial_cq_head = 0;
    uint32_t initial_cq_tail = 0;
};

struct RingStats {
    uint64_t submissions = 0;
    uint64_t completions = 0;
    uint64_t cancelations = 0;
    uint64_t cq_overflows = 0;
};

/*
 * Backend contract:
 *   - start() receives a unique token, a copy of the SQE and the resolved
 *     fixed-buffer view.  It may complete synchronously by invoking done().
 *   - cancel() must stop the operation and must not invoke done().  It
 *     returns true when the backend accepted the cancelation.
 *
 * The scheduler itself remains the single owner of completion state, which is
 * what makes "exactly one CQE per SQE" enforceable even if a backend loses a
 * late completion race.
 */
class Backend {
public:
    struct Op {
        uint64_t token;
        SQE sqe;
        BufferView buffer;
    };

    using Completion = std::function<void(uint64_t token, int32_t result)>;

    virtual ~Backend() = default;
    virtual void start(const Op& op, Completion done) = 0;
    virtual bool cancel(uint64_t token) = 0;
};

/*
 * Deterministic backend useful for tests, examples and controlled embeddings.
 * Operations remain pending until complete()/complete_user_data() is called.
 */
class ManualBackend final : public Backend {
public:
    void start(const Op& op, Completion done) override;
    bool cancel(uint64_t token) override;

    bool complete(uint64_t token, int32_t result);
    bool complete_user_data(uint64_t user_data, int32_t result);

    const Op* find_user_data(uint64_t user_data) const;
    std::size_t pending_count() const;
    void clear();

private:
    struct Pending {
        Op op;
        Completion done;
    };

    std::map<uint64_t, Pending> pending_;
};

/*
 * Submission/completion ring plus the dependency scheduler.
 *
 * Single-threaded by design: callers serialize SQ access and backend
 * completion callbacks onto the owner thread (or provide their own lock).
 */
class Ring {
public:
    explicit Ring(RingConfig config = RingConfig{}, Backend* backend = nullptr);
    ~Ring();

    Ring(const Ring&) = delete;
    Ring& operator=(const Ring&) = delete;
    Ring(Ring&&) = delete;
    Ring& operator=(Ring&&) = delete;

    /* ---- submission side ------------------------------------------------ */
    SQE* get_sqe();
    bool push_sqe(const SQE& sqe);
    std::size_t submit();

    uint32_t sq_entries() const { return sq_entries_; }
    uint32_t sq_head() const { return sq_head_; }
    uint32_t sq_tail() const { return sq_tail_; }
    uint32_t sq_flags() const { return sq_flags_; }
    std::size_t sq_pending() const;
    std::size_t sq_space_left() const;

    /* ---- completion side ------------------------------------------------ */
    bool cq_ready() const;
    std::size_t cq_ready_count() const;
    std::size_t cq_total_ready() const;
    const CQE* peek_cqe();
    bool cqe_seen();
    bool cqe_seen(const CQE* cqe);

    std::size_t drain_overflow();
    std::size_t overflow_count() const { return overflow_.size(); }
    uint32_t cq_entries() const { return cq_entries_; }
    uint32_t cq_head() const { return cq_head_; }
    uint32_t cq_tail() const { return cq_tail_; }

    /* ---- fixed buffers -------------------------------------------------- */
    int register_buffers(std::vector<FixedBuffer> buffers);
    void unregister_buffers();
    std::size_t registered_buffers() const { return fixed_buffers_.size(); }

    /* ---- backend and event progression ---------------------------------- */
    void set_backend(Backend* backend) { backend_ = backend; }
    Backend* backend() const { return backend_; }

    uint64_t now_ms() const { return now_ms_; }
    void advance_time(uint64_t delta_ms);
    void poll();

    /*
     * Convenience completion for owner-thread integrations.  It first asks the
     * backend to forget/cancel the token, then completes exactly once.  A late
     * backend callback for the same token is harmlessly ignored.
     */
    bool complete(uint64_t user_data, int32_t result);
    bool complete_token(uint64_t token, int32_t result);

    const RingStats& stats() const { return stats_; }

private:
    enum class RequestState : uint8_t { Waiting, InFlight, Completed };
    enum class FinishMode : uint8_t { Normal, NoLinkPropagation };

    struct Request {
        SQE sqe{};
        uint64_t token = 0;
        int64_t link_prev = -1;
        int64_t link_next = -1;
        RequestState state = RequestState::Waiting;
        int32_t result = 0;
        bool started = false;
        bool completed = false;
        bool cqe_posted = false;
        bool timeout_armed = false;
        bool timeout_fired = false;
        bool in_backend = false;
        bool link_hard = false;
        uint64_t timeout_deadline = 0;
        int64_t timeout_target = -1;
    };

    static bool is_power_of_two(uint32_t value);
    static bool has_outgoing_link(const SQE& sqe);
    static bool is_link_timeout(const SQE& sqe);
    static bool is_data_op(const SQE& sqe);
    static bool is_failure(const Request& request);
    static uint64_t saturating_add(uint64_t lhs, uint64_t rhs);

    Request& request_at(std::size_t index);
    const Request& request_at(std::size_t index) const;

    std::size_t add_request(const SQE& sqe);
    void reconcile_late_successor(std::size_t pred_index);
    void arm_linked_timeout(std::size_t pred_index);

    bool can_start(const Request& request, std::size_t index) const;
    bool drain_barrier_satisfied(std::size_t index) const;
    bool earlier_drain_cleared(std::size_t index) const;
    void start_request(std::size_t index);
    void execute_async_cancel(std::size_t index);
    bool lookup_cancel_target(uint64_t user_data, std::size_t self_index,
                              std::size_t* target_index, bool* found_completed) const;

    void finish_request(std::size_t index, int32_t result, FinishMode mode);
    void cancel_remainder(std::size_t first_index);
    void cancel_timeout_early(std::size_t timeout_index);
    void fire_expired_timeouts();
    bool fire_timeout(std::size_t timeout_index);

    void post_cqe(const CQE& cqe);
    bool emit_cqe_if_needed(std::size_t index);

    void pump();
    void request_pump();
    void on_backend_completion(uint64_t token, int32_t result);

    int validate_fixed_buffer(const SQE& sqe, BufferView* view) const;

    uint32_t sq_entries_ = 0;
    uint32_t sq_mask_ = 0;
    uint32_t sq_head_ = 0;
    uint32_t sq_tail_ = 0;
    std::vector<SQE> sq_ring_;
    uint32_t sq_flags_ = 0;

    uint32_t cq_entries_ = 0;
    uint32_t cq_mask_ = 0;
    uint32_t cq_head_ = 0;
    uint32_t cq_tail_ = 0;
    std::vector<CQE> cq_ring_;
    std::deque<CQE> overflow_;

    std::vector<std::unique_ptr<Request>> requests_;
    int64_t last_link_tail_ = -1;

    std::vector<FixedBuffer> fixed_buffers_;
    Backend* backend_ = nullptr;
    uint64_t now_ms_ = 0;
    RingStats stats_{};
    bool pumping_ = false;
};

}  // namespace uringcore

#endif  // URINGCORE_RING_HPP

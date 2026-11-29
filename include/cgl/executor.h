// cgl::executor - Deterministic-safe multi-stream DAG executor with
// IF/WHILE conditional barriers, iteration caps and causal-order checking.
//
// Frames (one per graph / conditional-body instantiation) are drained
// recursively: a worker that must wait on a nested frame joins in executing
// that frame's jobs instead of sleeping, so nested conditionals cannot
// deadlock even when the runtime has a single worker thread.
#ifndef CGL_EXECUTOR_H
#define CGL_EXECUTOR_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>

#include "cgl/algorithm.h"

namespace cgl {

struct ExecOptions {
    // 0 lets the runtime pick hardware_concurrency.
    uint32_t workerThreads = 0;
    // Global ceiling for WHILE bodies that do not set their own limit.
    uint32_t maxIterations = 1u << 20;
    // Shuffle the ready queue each run to explore arbitrary interleavings.
    bool shuffleReady = true;
    uint64_t randomSeed = 0xC0FFEEull;
};

struct ExecResult {
    StatusError error;
    std::unordered_map<NodeId, uint32_t> nodeRuns;  // top-level invocations
    uint32_t maxObservedParallelism = 0;
    uint32_t whileIterations = 0;
};

class Runtime {
public:
    explicit Runtime(ExecOptions opts = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    ExecResult Execute(const Graph& graph);

private:
    struct Frame {
        const Graph* graph = nullptr;
        std::vector<uint32_t> remaining;  // outstanding predecessor count
        std::size_t total = 0;
        std::size_t done = 0;
        bool finished = false;
    };

    struct Job {
        Frame* frame;
        NodeId id;
    };

    ExecOptions opts_;
    std::vector<std::thread> workers_;
    std::mutex sched_;
    std::condition_variable workCv_;
    std::deque<Job> ready_;
    bool shutdown_ = false;
    uint32_t active_ = 0;
    uint32_t maxParallel_ = 0;
    StatusError fatal_;
    std::mt19937_64 rng_;

    std::unordered_map<const Node*, uint64_t> finishTick_;
    std::unordered_map<const Node*, uint32_t> runCount_;
    std::atomic<uint64_t> tick_{0};
    uint32_t whileIterations_ = 0;

    void WorkerLoop();
    void DrainFrame(Frame* frame);
    bool TryPop(Job& job);
    void RunNode(Frame* frame, NodeId id);
    void ReleaseSuccessors(Frame* frame, NodeId id);
    void CompleteNode(Frame* frame, NodeId id);
    void FailLocked(const StatusError& err);
    bool EvaluateConditional(const Node& node, uint32_t iteration);
};

inline Runtime::Runtime(ExecOptions opts)
    : opts_(std::move(opts)), rng_(opts_.randomSeed) {
    uint32_t hw = std::thread::hardware_concurrency();
    if (hw == 0) hw = 4;
    uint32_t count = opts_.workerThreads == 0 ? hw : opts_.workerThreads;
    if (count == 0) count = 1;
    workers_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        workers_.emplace_back([this] { WorkerLoop(); });
    }
}

inline Runtime::~Runtime() {
    {
        std::lock_guard<std::mutex> lock(sched_);
        shutdown_ = true;
    }
    workCv_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
}

inline void Runtime::FailLocked(const StatusError& err) {
    if (!fatal_) fatal_ = err;
    workCv_.notify_all();
}

inline bool Runtime::EvaluateConditional(const Node& node,
                                         uint32_t iteration) {
    (void)iteration;
    if (node.cond.predicate) return node.cond.predicate();
    // No host predicate means the simulated device flag reads false.
    return false;
}

inline bool Runtime::TryPop(Job& job) {
    // Caller holds sched_.
    if (ready_.empty()) return false;
    job = ready_.front();
    ready_.pop_front();
    ++active_;
    if (active_ > maxParallel_) maxParallel_ = active_;
    return true;
}

inline void Runtime::ReleaseSuccessors(Frame* frame, NodeId id) {
    // Caller holds sched_.
    for (NodeId s : frame->graph->succs[id]) {
        if (--frame->remaining[s] == 0) {
            ready_.push_back({frame, s});
        }
    }
    if (opts_.shuffleReady && ready_.size() > 1) {
        std::shuffle(ready_.begin(), ready_.end(), rng_);
    }
    workCv_.notify_all();
}

inline void Runtime::CompleteNode(Frame* frame, NodeId id) {
    // Caller holds sched_.
    const Graph& g = *frame->graph;
    const Node& node = g.nodes[id];
    const uint64_t myTick = finishTick_[&node];
    for (NodeId p : g.preds[id]) {
        auto it = finishTick_.find(&g.nodes[p]);
        if (it == finishTick_.end()) {
            FailLocked({Status::ExecutorError,
                        "causal violation: node started before predecessor"});
            return;
        }
        if (it->second >= myTick) {
            FailLocked({Status::ExecutorError,
                        "causal violation: predecessor finished after node"});
            return;
        }
    }
    ++runCount_[&node];
    ++frame->done;
    ReleaseSuccessors(frame, id);
}

inline void Runtime::RunNode(Frame* frame, NodeId id) {
    {
        std::lock_guard<std::mutex> lock(sched_);
        if (fatal_) return;
    }
    const Graph& g = *frame->graph;
    const Node& node = g.nodes[id];

    if (node.type == NodeType::Conditional) {
        const uint32_t cap = node.cond.maxIterations == 0
                                 ? opts_.maxIterations
                                 : node.cond.maxIterations;
        if (node.cond.kind == CondKind::If) {
            if (EvaluateConditional(node, 0) && node.cond.body &&
                !node.cond.body->nodes.empty()) {
                Frame body;
                body.graph = node.cond.body.get();
                DrainFrame(&body);
            }
        } else {
            uint32_t iteration = 0;
            while (EvaluateConditional(node, iteration)) {
                if (iteration >= cap) {
                    std::lock_guard<std::mutex> lock(sched_);
                    FailLocked({Status::IterationLimit,
                                "WHILE body exceeded maximum iteration cap"});
                    return;
                }
                if (!node.cond.body || node.cond.body->nodes.empty()) break;
                Frame body;
                body.graph = node.cond.body.get();
                DrainFrame(&body);
                {
                    std::lock_guard<std::mutex> lock(sched_);
                    if (fatal_) return;
                }
                ++iteration;
                ++whileIterations_;
            }
        }
        // Barrier point: successors only become runnable after the whole
        // body (all iterations) has drained.
        if (node.work) node.work();
        const uint64_t tick = tick_.fetch_add(1) + 1;
        std::lock_guard<std::mutex> lock(sched_);
        finishTick_[&node] = tick;
        CompleteNode(frame, id);
        return;
    }

    if (node.type == NodeType::Kernel && node.work) node.work();
    const uint64_t tick = tick_.fetch_add(1) + 1;
    std::lock_guard<std::mutex> lock(sched_);
    finishTick_[&node] = tick;
    CompleteNode(frame, id);
}

inline void Runtime::DrainFrame(Frame* frame) {
    frame->total = frame->graph->nodes.size();
    frame->remaining.assign(frame->total, 0);
    frame->done = 0;
    frame->finished = false;
    if (frame->total == 0) {
        frame->finished = true;
        return;
    }
    for (std::size_t i = 0; i < frame->total; ++i) {
        frame->remaining[i] =
            static_cast<uint32_t>(frame->graph->preds[i].size());
    }
    {
        std::lock_guard<std::mutex> lock(sched_);
        if (fatal_) return;
        for (std::size_t i = 0; i < frame->total; ++i) {
            if (frame->remaining[i] == 0) {
                ready_.push_back({frame, static_cast<NodeId>(i)});
            }
        }
        if (opts_.shuffleReady && ready_.size() > 1) {
            std::shuffle(ready_.begin(), ready_.end(), rng_);
        }
        workCv_.notify_all();
    }

    // Cooperative drain: execute jobs belonging to this frame ourselves,
    // while other workers also pull from the shared queue. This cannot
    // deadlock on nested frames.
    while (true) {
        Job job{nullptr, kInvalidNode};
        {
            std::unique_lock<std::mutex> lock(sched_);
            if (fatal_) return;
            if (frame->done == frame->total) {
                frame->finished = true;
                return;
            }
            // Prefer this frame's jobs; otherwise help with any ready job.
            auto own = std::find_if(
                ready_.begin(), ready_.end(),
                [&](const Job& j) { return j.frame == frame; });
            if (own != ready_.end()) {
                job = *own;
                ready_.erase(own);
                ++active_;
                if (active_ > maxParallel_) maxParallel_ = active_;
            } else if (!ready_.empty()) {
                // No job for this frame right now: help drain whatever is
                // runnable (often a nested frame that will unblock us).
                TryPop(job);
            } else {
                // Nothing runnable anywhere. The predicate also watches this
                // frame's completion so a notification sent between unlock
                // and wait cannot be lost.
                const std::size_t target = frame->total;
                workCv_.wait(lock, [&] {
                    return shutdown_ || fatal_ || !ready_.empty() ||
                           frame->done == target;
                });
                continue;
            }
        }
        RunNode(job.frame, job.id);
        {
            std::lock_guard<std::mutex> lock(sched_);
            --active_;
        }
    }
}

inline void Runtime::WorkerLoop() {
    while (true) {
        Job job{nullptr, kInvalidNode};
        {
            std::unique_lock<std::mutex> lock(sched_);
            workCv_.wait(lock, [&] {
                return shutdown_ || !ready_.empty();
            });
            if (shutdown_ && ready_.empty()) return;
            if (ready_.empty()) return;
            TryPop(job);
        }
        RunNode(job.frame, job.id);
        {
            std::lock_guard<std::mutex> lock(sched_);
            --active_;
        }
    }
}

inline ExecResult Runtime::Execute(const Graph& graph) {
    ExecResult result;
    StatusError st = TopologicalSort(graph);
    if (st) {
        result.error = st;
        return result;
    }
    {
        std::lock_guard<std::mutex> lock(sched_);
        fatal_ = {};
        ready_.clear();
        active_ = 0;
        maxParallel_ = 0;
        finishTick_.clear();
        runCount_.clear();
        tick_.store(0);
        whileIterations_ = 0;
    }

    Frame top;
    top.graph = &graph;
    DrainFrame(&top);

    {
        std::lock_guard<std::mutex> lock(sched_);
        result.error = fatal_;
        ready_.clear();
        result.maxObservedParallelism = maxParallel_;
        result.whileIterations = whileIterations_;
        for (const Node& n : graph.nodes) {
            auto it = runCount_.find(&n);
            result.nodeRuns[n.id] = it == runCount_.end() ? 0u : it->second;
        }
    }
    return result;
}

}  // namespace cgl

#endif  // CGL_EXECUTOR_H

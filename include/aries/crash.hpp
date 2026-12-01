#pragma once

#include "aries/log_record.hpp"

#include <functional>
#include <stdexcept>
#include <string>
#include <utility>

namespace aries {

enum class CrashPoint {
    WalAppended,         // A WAL frame is durably written.
    PageFlushed,         // A page frame is durably written.
    CheckpointEnd,       // END_CHECKPOINT is durable.
    AnalysisDone,        // Analysis phase finished.
    RedoApplied,         // One redo record applied and its page flushed.
    UndoClrDone,         // One CLR compensation step is fully durable.
    RecoveryDone,        // Recovery completed and terminal ENDs written.
};

struct CrashEvent {
    CrashPoint point = CrashPoint::WalAppended;
    uint64_t seq = 0;  // Monotonic event counter for the controller.
    Lsn lsn = 0;
    LogType type = LogType::Update;
    PageId page = 0;
};

// Thrown by a test hook to simulate an immediate process crash at a defined
// durability boundary. The engine never catches it; the test abandons the
// engine instance and reopens the same durable directory.
class InjectedCrash : public std::runtime_error {
public:
    InjectedCrash(const std::string& message, CrashEvent event)
        : std::runtime_error(message), event_(std::move(event)) {}

    const CrashEvent& event() const noexcept { return event_; }

private:
    CrashEvent event_;
};

class CrashController {
public:
    using Hook = std::function<void(const CrashEvent&)>;

    void setHook(Hook hook) { hook_ = std::move(hook); }
    void clearHook() { hook_ = nullptr; }
    bool hasHook() const { return static_cast<bool>(hook_); }

    void emit(const CrashEvent& event) {
        CrashEvent counted = event;
        counted.seq = ++sequence_;
        if (hook_) {
            hook_(counted);
        }
    }

    uint64_t eventCount() const noexcept { return sequence_; }

private:
    Hook hook_;
    uint64_t sequence_ = 0;
};

}  // namespace aries

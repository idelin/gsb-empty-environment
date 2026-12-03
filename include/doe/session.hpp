// SPDX-License-Identifier: MIT
//
// Mailbox session atomicity and state isolation.
//
// A single physical DOE mailbox is a shared resource: DW fragments of one
// data object must never be reassembled into another party's buffer.
// SessionManager gives every request an isolated DoeSession (own frame
// decoder and chunk assembler) and grants exclusive, RAII-protected ownership
// of the mailbox to one session at a time. Concurrent parties either wait for
// the lease or receive SessionBusy; fragment routing always targets the lease
// holder, so interleaved writes cannot pollute a sibling session.

#pragma once

#include "doe/assembler.hpp"
#include "doe/audit.hpp"
#include "doe/frame_parser.hpp"
#include "doe/whitelist.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace doe {

enum class SessionState { Open, Active, Complete, Failed, Aborted, Closed };

const char* toString(SessionState state);

// One party's outstanding DOE transaction. All reassembly state is private to
// this object; a session is touched only by its lease owner (or by the
// SessionManager routing API while the lease is held).
class DoeSession {
public:
    std::uint64_t id() const noexcept { return id_; }
    const std::string& party() const noexcept { return party_; }
    SessionState state() const noexcept { return state_.load(); }
    const Status& terminalError() const noexcept { return terminal_error_; }
    std::uint64_t routedDwords() const noexcept {
        return routed_dwords_.load();
    }

    FrameDecoder& decoder() noexcept { return decoder_; }
    const FrameDecoder& decoder() const noexcept { return decoder_; }

    SequencedAssembler& chunkAssembler() noexcept { return chunks_; }

    void markActive();
    void markComplete();
    void markFailed(ErrorCode code, std::string reason);
    void markAborted();
    void noteRoutedDword() { routed_dwords_.fetch_add(1); }

private:
    friend class SessionManager;
    DoeSession(std::uint64_t id, std::string party, PolicyLimits limits,
               std::size_t chunk_max_bytes);

    std::uint64_t id_;
    std::string party_;
    std::atomic<SessionState> state_{SessionState::Open};
    Status terminal_error_;
    FrameDecoder decoder_;
    SequencedAssembler chunks_;
    std::atomic<std::uint64_t> routed_dwords_{0};
};

class SessionManager {
public:
    using Clock = std::function<std::uint64_t()>;

    static constexpr std::uint32_t kTryOnce = 0U;
    static constexpr std::uint32_t kWaitForever = 0xFFFFFFFFU;

    SessionManager(const SecurityPolicy& policy, AuditLog* audit = nullptr,
                   Clock clock = {});

    // Create an isolated session for a named management party.
    Result<std::shared_ptr<DoeSession>> openSession(std::string party);

    std::shared_ptr<DoeSession> session(std::uint64_t id) const;
    void closeSession(std::uint64_t id);
    std::size_t sessionCount() const;

    bool mailboxHeld() const;
    std::uint64_t holderSessionId() const;
    std::string holderParty() const;

    // Exclusive lease acquisition. timeout_ms == kTryOnce fails immediately
    // with SessionBusy when the mailbox is held; otherwise waits up to the
    // given milliseconds (kWaitForever blocks until released).
    Status acquire(const std::shared_ptr<DoeSession>& session,
                   std::uint32_t timeout_ms = kTryOnce);
    void release(const std::shared_ptr<DoeSession>& session);

    // RAII lease: releases the mailbox on scope exit / move destruction.
    class Lease {
    public:
        Lease() = default;
        Lease(SessionManager* manager, std::shared_ptr<DoeSession> session);
        ~Lease();
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;

        bool held() const noexcept { return held_; }
        const std::shared_ptr<DoeSession>& session() const noexcept {
            return session_;
        }
        std::uint64_t sessionId() const noexcept {
            return session_ ? session_->id() : 0;
        }
        const std::string& party() const {
            return session_ ? session_->party() : kEmpty;
        }
        void release();

    private:
        static const std::string kEmpty;
        SessionManager* manager_ = nullptr;
        std::shared_ptr<DoeSession> session_;
        bool held_ = false;
    };

    // Convenience factory returning an RAII Lease or an error Result.
    Result<Lease> lease(const std::shared_ptr<DoeSession>& session,
                        std::uint32_t timeout_ms = kTryOnce);

    // Route a mailbox DW/bytes to the current lease holder's decoder. These are
    // the safe entry points for event-driven (interrupt/poll) integrations:
    // data is never delivered to a non-owner session.
    Status routeReadDword(std::uint32_t dword);
    Status routeReadBytes(const std::uint8_t* data, std::size_t size);

    // Submit a numbered chunk to a specific session's sequence assembler.
    Status submitChunk(std::uint64_t session_id, std::uint32_t sequence,
                       const std::uint8_t* data, std::size_t size);

private:
    void emit(AuditCategory category, ErrorCode code,
              const std::string& party, std::uint64_t session_id,
              ProtocolId protocol, std::uint32_t length_dwords,
              std::string detail);
    std::uint64_t nowMs() const;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    SecurityPolicy policy_;
    AuditLog* audit_;
    Clock clock_;
    std::unordered_map<std::uint64_t, std::shared_ptr<DoeSession>> sessions_;
    std::uint64_t next_session_id_ = 1;
    std::uint64_t holder_id_ = 0;
};

} // namespace doe

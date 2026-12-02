#pragma once

// Monotonic 32-bit Invocation Counter enforcement.
//
// The security context is identified by the tuple
// `(ClientTitle, ServerTitle, Suite)` as required by the task. Within one
// association each sender owns an independent IC sequence (the GCM IV uses
// the *sender* System Title), so the tracker keeps one high-water mark per
// direction inside the context.
//
// Counters are persisted through an injectable IcPersistence so that a
// meter/gateway restart cannot reset the replay window. A file-backed
// implementation is provided; hosts may supply their own (e.g. flash/KV).

#include "dlms/common.hpp"
#include "dlms/error.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace dlms {

enum class Direction : std::uint8_t {
    ClientToServer = 0,  // frames sent by the client (CT in IV)
    ServerToClient = 1   // frames sent by the server (ST in IV)
};

struct IcScope {
    Bytes client_title;  // exactly 8 bytes
    Bytes server_title;  // exactly 8 bytes
    std::uint8_t suite = 0;

    // Stable persistence/cache key including the direction.
    std::string key(Direction direction) const;
    std::string context_key() const;
};

class IcPersistence {
public:
    virtual ~IcPersistence();

    // Returns the stored high-water mark. Returns false when no record exists
    // or the store cannot be read (the tracker treats absence as a fresh
    // counter; I/O errors should be surfaced by the implementation via its own
    // logging and a later store failure).
    virtual bool load(const std::string& scope_key, std::uint32_t& high_water) = 0;

    // Durably persists the new high-water mark. Returns false on I/O failure.
    virtual bool store(const std::string& scope_key, std::uint32_t high_water) = 0;
};

// In-memory store (default; also useful for unit tests).
class MemoryIcStore final : public IcPersistence {
public:
    bool load(const std::string& scope_key, std::uint32_t& high_water) override;
    bool store(const std::string& scope_key, std::uint32_t high_water) override;

    void clear();
    std::size_t size() const;

private:
    std::map<std::string, std::uint32_t> records_;
};

// Minimal zero-dependency file store: one `key=decimal-ic` line per scope.
// Writes are flushed and the file is rewritten on every advance so the
// high-water mark survives process restart.
class FileIcStore final : public IcPersistence {
public:
    explicit FileIcStore(std::string path);
    ~FileIcStore() override;

    bool load(const std::string& scope_key, std::uint32_t& high_water) override;
    bool store(const std::string& scope_key, std::uint32_t high_water) override;

    const std::string& path() const { return path_; }

private:
    void ensure_loaded();
    bool write_all();

    std::string path_;
    std::map<std::string, std::uint32_t> records_;
    bool loaded_ = false;
};

class IcTracker {
public:
    // persistence == nullptr selects an internal MemoryIcStore.
    explicit IcTracker(IcPersistence* persistence = nullptr);

    // Validates `ic` against the persisted/cached high-water mark WITHOUT
    // advancing it. Call commit() only after the frame fully verifies.
    Status check(const IcScope& scope, Direction direction, std::uint32_t ic) const;

    // Advances and persists the high-water mark. Must be called after check()
    // succeeds and all cryptographic verification passed.
    Status commit(const IcScope& scope, Direction direction, std::uint32_t ic);

    // Convenience: check + commit in one step (use only when the frame has
    // already been fully verified).
    Status check_and_commit(const IcScope& scope, Direction direction, std::uint32_t ic);

    std::optional<std::uint32_t> high_water(const IcScope& scope, Direction direction) const;

    IcPersistence& persistence() { return *persistence_; }

private:
    std::unique_ptr<MemoryIcStore> owned_memory_;
    IcPersistence* persistence_ = nullptr;
    mutable std::map<std::string, std::uint32_t> cache_;

    bool lookup(const std::string& key, std::uint32_t& value) const;
};

}  // namespace dlms

#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "dlms/auth/common.hpp"

namespace dlms {
namespace auth {

struct InvocationCounterKey {
    SystemTitle sender_system_title;
    SystemTitle receiver_system_title;
    SecuritySuite suite = SecuritySuite::Suite0;

    bool operator==(const InvocationCounterKey& other) const noexcept {
        return sender_system_title == other.sender_system_title &&
               receiver_system_title == other.receiver_system_title &&
               suite == other.suite;
    }

    bool operator<(const InvocationCounterKey& other) const noexcept {
        if (sender_system_title != other.sender_system_title) {
            return sender_system_title.bytes < other.sender_system_title.bytes;
        }
        if (receiver_system_title != other.receiver_system_title) {
            return receiver_system_title.bytes < other.receiver_system_title.bytes;
        }
        return static_cast<std::uint8_t>(suite) <
               static_cast<std::uint8_t>(other.suite);
    }
};

class InvocationCounterStore {
public:
    virtual ~InvocationCounterStore() = default;

    // A nullopt result means that the key has never been used.
    virtual Result<std::optional<std::uint32_t>> load(
        const InvocationCounterKey& key) = 0;

    virtual Status save(const InvocationCounterKey& key,
                        std::uint32_t invocation_counter) = 0;
};

class MemoryInvocationCounterStore final : public InvocationCounterStore {
public:
    Result<std::optional<std::uint32_t>> load(
        const InvocationCounterKey& key) override;

    Status save(const InvocationCounterKey& key,
                std::uint32_t invocation_counter) override;

private:
    std::mutex mutex_;
    std::map<InvocationCounterKey, std::uint32_t> counters_;
};

class FileInvocationCounterStore final : public InvocationCounterStore {
public:
    explicit FileInvocationCounterStore(std::string path);

    Result<std::optional<std::uint32_t>> load(
        const InvocationCounterKey& key) override;

    Status save(const InvocationCounterKey& key,
                std::uint32_t invocation_counter) override;

    const std::string& path() const noexcept { return path_; }

private:
    Status ensure_loaded();
    Status persist();

    std::string path_;
    bool loaded_ = false;
    std::map<InvocationCounterKey, std::uint32_t> counters_;
};

Status validate_invocation_counter(std::uint32_t invocation_counter,
                                   const std::optional<std::uint32_t>& last_used);

Status check_and_commit_invocation_counter(
    InvocationCounterStore& store, const InvocationCounterKey& key,
    std::uint32_t invocation_counter);

Status check_invocation_counter(InvocationCounterStore& store,
                                const InvocationCounterKey& key,
                                std::uint32_t invocation_counter,
                                std::optional<std::uint32_t>& last_used);

}  // namespace auth
}  // namespace dlms

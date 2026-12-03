#include "dlms/auth/ic_store.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace dlms {
namespace auth {

namespace {

std::string title_hex(const SystemTitle& title) {
    static const char* digits = "0123456789abcdef";
    std::string output;
    output.reserve(16);
    for (std::uint8_t byte : title.bytes) {
        output.push_back(digits[(byte >> 4) & 0x0F]);
        output.push_back(digits[byte & 0x0F]);
    }
    return output;
}

Result<SystemTitle> parse_title_hex(const std::string& input) {
    if (input.size() != 16) {
        return Result<SystemTitle>::failure(
            ErrorCode::PersistenceFailure, "Invalid persisted System Title length");
    }
    Bytes bytes;
    bytes.reserve(8);
    for (std::size_t i = 0; i < input.size(); i += 2) {
        auto hex_digit = [](char value) -> int {
            if (value >= '0' && value <= '9') {
                return value - '0';
            }
            if (value >= 'a' && value <= 'f') {
                return value - 'a' + 10;
            }
            if (value >= 'A' && value <= 'F') {
                return value - 'A' + 10;
            }
            return -1;
        };
        const int high = hex_digit(input[i]);
        const int low = hex_digit(input[i + 1]);
        if (high < 0 || low < 0) {
            return Result<SystemTitle>::failure(
                ErrorCode::PersistenceFailure, "Invalid persisted System Title");
        }
        bytes.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return system_title_from_bytes(bytes);
}

}  // namespace

Result<std::optional<std::uint32_t>> MemoryInvocationCounterStore::load(
    const InvocationCounterKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = counters_.find(key);
    if (found == counters_.end()) {
        return Result<std::optional<std::uint32_t>>::success(std::nullopt);
    }
    return Result<std::optional<std::uint32_t>>::success(
        std::optional<std::uint32_t>(found->second));
}

Status MemoryInvocationCounterStore::save(const InvocationCounterKey& key,
                                          std::uint32_t invocation_counter) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (invocation_counter == UINT32_MAX) {
        return Status::failure(
            ErrorCode::InvocationCounterExhausted,
            "Invocation Counter 0xFFFFFFFF would saturate the 32-bit sequence");
    }
    auto existing = counters_.find(key);
    if (existing != counters_.end() && invocation_counter <= existing->second) {
        return Status::failure(
            ErrorCode::ReplayDetected,
            "Invocation Counter repeated or moved backwards in storage");
    }
    counters_[key] = invocation_counter;
    return Status::success();
}

FileInvocationCounterStore::FileInvocationCounterStore(std::string path)
    : path_(std::move(path)) {}

Status FileInvocationCounterStore::ensure_loaded() {
    if (loaded_) {
        return Status::success();
    }

    counters_.clear();
    std::ifstream input(path_);
    if (input.is_open()) {
        std::string line;
        while (std::getline(input, line)) {
            if (line.empty()) {
                continue;
            }
            std::istringstream stream(line);
            std::string sender_hex;
            std::string receiver_hex;
            unsigned int suite = 0;
            unsigned long long counter = 0;
            if (!(stream >> sender_hex >> receiver_hex >> suite >> counter) ||
                suite > 2 || counter > UINT32_MAX) {
                return Status::failure(
                    ErrorCode::PersistenceFailure,
                    "Invocation Counter store contains a malformed record");
            }
            auto sender = parse_title_hex(sender_hex);
            auto receiver = parse_title_hex(receiver_hex);
            if (!sender || !receiver) {
                return Status::failure(
                    ErrorCode::PersistenceFailure,
                    "Invocation Counter store contains an invalid System Title");
            }
            InvocationCounterKey key;
            key.sender_system_title = sender.value;
            key.receiver_system_title = receiver.value;
            key.suite = static_cast<SecuritySuite>(suite);
            counters_[key] = static_cast<std::uint32_t>(counter);
        }
    } else {
        std::error_code exists_error;
        const bool exists = std::filesystem::exists(path_, exists_error);
        if (exists_error || exists) {
            return Status::failure(
                ErrorCode::PersistenceFailure,
                "Unable to open the Invocation Counter store");
        }
    }

    loaded_ = true;
    return Status::success();
}

Result<std::optional<std::uint32_t>> FileInvocationCounterStore::load(
    const InvocationCounterKey& key) {
    auto loaded = ensure_loaded();
    if (!loaded) {
        return Result<std::optional<std::uint32_t>>(loaded);
    }
    auto found = counters_.find(key);
    if (found == counters_.end()) {
        return Result<std::optional<std::uint32_t>>::success(std::nullopt);
    }
    return Result<std::optional<std::uint32_t>>::success(
        std::optional<std::uint32_t>(found->second));
}

Status FileInvocationCounterStore::save(const InvocationCounterKey& key,
                                        std::uint32_t invocation_counter) {
    auto loaded = ensure_loaded();
    if (!loaded) {
        return loaded;
    }
    if (invocation_counter == UINT32_MAX) {
        return Status::failure(
            ErrorCode::InvocationCounterExhausted,
            "Invocation Counter 0xFFFFFFFF would saturate the 32-bit sequence");
    }
    auto previous = counters_.find(key);
    if (previous != counters_.end() &&
        invocation_counter <= previous->second) {
        return Status::failure(
            ErrorCode::ReplayDetected,
            "Invocation Counter would not increase in persistent storage");
    }
    std::optional<std::uint32_t> previous_value;
    if (previous != counters_.end()) {
        previous_value = previous->second;
    }
    counters_[key] = invocation_counter;
    Status persisted = persist();
    if (!persisted) {
        if (previous_value) {
            counters_[key] = *previous_value;
        } else {
            counters_.erase(key);
        }
        return persisted;
    }
    return Status::success();
}

Status FileInvocationCounterStore::persist() {
    const std::string temporary_path = path_ + ".tmp";
    {
        std::ofstream output(temporary_path, std::ios::trunc);
        if (!output.is_open()) {
            return Status::failure(
                ErrorCode::PersistenceFailure,
                "Unable to create the Invocation Counter temporary file");
        }
        for (const auto& entry : counters_) {
            output << title_hex(entry.first.sender_system_title) << ' '
                   << title_hex(entry.first.receiver_system_title) << ' '
                   << static_cast<unsigned int>(entry.first.suite) << ' '
                   << entry.second << '\n';
        }
        output.flush();
        if (!output.good()) {
            return Status::failure(
                ErrorCode::PersistenceFailure,
                "Unable to write the Invocation Counter store");
        }
    }
    if (std::rename(temporary_path.c_str(), path_.c_str()) != 0) {
        std::remove(temporary_path.c_str());
        return Status::failure(
            ErrorCode::PersistenceFailure,
            "Unable to atomically replace the Invocation Counter store");
    }
    return Status::success();
}

Status validate_invocation_counter(
    std::uint32_t invocation_counter,
    const std::optional<std::uint32_t>& last_used) {
    if (invocation_counter == UINT32_MAX) {
        return Status::failure(
            ErrorCode::InvocationCounterExhausted,
            "Invocation Counter 0xFFFFFFFF would saturate the 32-bit sequence");
    }
    if (last_used) {
        if (*last_used == UINT32_MAX) {
            return Status::failure(
                ErrorCode::InvocationCounterExhausted,
                "Invocation Counter sequence is already exhausted");
        }
        if (invocation_counter <= *last_used) {
            return Status::failure(
                ErrorCode::ReplayDetected,
                "Invocation Counter repeated or moved backwards");
        }
    }
    return Status::success();
}

Status check_invocation_counter(InvocationCounterStore& store,
                                const InvocationCounterKey& key,
                                std::uint32_t invocation_counter,
                                std::optional<std::uint32_t>& last_used) {
    auto loaded = store.load(key);
    if (!loaded) {
        return Status::failure(loaded.status.code, loaded.status.message);
    }
    last_used = loaded.value;
    return validate_invocation_counter(invocation_counter, last_used);
}

Status check_and_commit_invocation_counter(
    InvocationCounterStore& store, const InvocationCounterKey& key,
    std::uint32_t invocation_counter) {
    std::optional<std::uint32_t> last_used;
    Status checked = check_invocation_counter(store, key, invocation_counter, last_used);
    if (!checked) {
        return checked;
    }
    return store.save(key, invocation_counter);
}

}  // namespace auth
}  // namespace dlms

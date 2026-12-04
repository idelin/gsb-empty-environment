#pragma once

#include "te_integrity/common.hpp"
#include "te_integrity/path_guard.hpp"
#include "te_integrity/policy.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace te_integrity {

struct TsdEntry {
    std::string path;
    std::string owner;
    std::string group;
    std::uint16_t mode = 0;
    bool suid = false;
    bool sgid = false;
    std::uint64_t size = 0;
    std::string sha256;
    bool signature_trusted = false;
    std::string signature;

    std::string signed_payload() const;
};

using SignatureVerifier =
    std::function<bool(const std::string& signed_payload, const std::string& signature)>;

struct TsdLoadOptions {
    SignatureVerifier verifier;
    bool allow_untrusted = false;
};

struct TsdLoadResult {
    Status status;
    std::vector<TsdEntry> entries;
};

class TsdParser {
public:
    explicit TsdParser(PathGuard path_guard);

    TsdLoadResult parse(std::string_view text,
                        const TsdLoadOptions& options) const;
    TsdLoadResult parse_file(const std::string& file_path,
                             const TsdLoadOptions& options) const;

private:
    PathGuard path_guard_;
};

class TsdDatabase {
public:
    explicit TsdDatabase(const PolicyState& policy,
                         std::string trusted_root = "/");

    TsdLoadResult load_text(std::string_view text,
                            const TsdLoadOptions& options);
    TsdLoadResult load_file(const std::string& file_path,
                            const TsdLoadOptions& options);

    Status clear();
    Status erase(std::string_view canonical_path);

    bool lookup(const std::string& canonical_path, TsdEntry& entry) const;
    std::size_t size() const;
    std::vector<std::string> paths() const;

    const PathGuard& path_guard() const noexcept { return path_guard_; }

private:
    const PolicyState& policy_;
    PathGuard path_guard_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, TsdEntry> entries_;
};

}

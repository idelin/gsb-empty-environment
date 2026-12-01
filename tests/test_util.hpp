#pragma once

#include "aries/database.hpp"
#include "aries/log_record.hpp"

#include <cstdint>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <ostream>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include <unistd.h>

// Lets the REQUIRE_EQ failure formatter print log enum values.
inline std::ostream& operator<<(std::ostream& os, aries::LogType type) {
    return os << aries::logTypeName(type);
}

namespace aries_test {

inline std::filesystem::path testRoot() {
    const char* tmpdir = std::getenv("TMPDIR");
    std::filesystem::path root;
    if (tmpdir != nullptr && *tmpdir != '\0') {
        root = std::filesystem::path(tmpdir) / "aries-tests";
    } else {
        root = std::filesystem::current_path() / ".aries-tests";
    }
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    return root;
}

// RAII unique per-test directory under the private TMPDIR scratch area.
class TempDir {
public:
    explicit TempDir(const std::string& label) {
        static std::atomic<uint64_t> counter{0};
        const uint64_t n = counter.fetch_add(1);
        std::mt19937_64 rng(
            std::chrono::steady_clock::now().time_since_epoch().count() + n);
        const uint64_t salt = rng();
        path_ = testRoot() /
                (label + "-" + std::to_string(::getpid()) + "-" +
                 std::to_string(n) + "-" + std::to_string(salt & 0xFFFFFFULL));
        std::error_code ec;
        std::filesystem::create_directories(path_, ec);
        if (ec) {
            throw std::runtime_error("cannot create temp dir: " +
                                     path_.string() + ": " + ec.message());
        }
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::filesystem::path& path() const noexcept { return path_; }
    std::string str() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

inline std::vector<uint8_t> patternPayload(uint64_t seed, size_t length) {
    std::vector<uint8_t> out(length);
    uint64_t state = seed == 0 ? 0x9E3779B97F4A7C15ULL : seed;
    for (size_t i = 0; i < length; ++i) {
        state += 0x9E3779B97F4A7C15ULL;
        uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        z ^= z >> 31;
        out[i] = static_cast<uint8_t>((z >> ((i % 8U) * 8U)) & 0xFFU);
    }
    return out;
}

inline std::vector<uint8_t> fixedPayload(uint8_t tag, uint64_t a, uint64_t b,
                                        size_t length) {
    std::vector<uint8_t> out(length, tag);
    for (size_t i = 0; i < length; ++i) {
        out[i] = static_cast<uint8_t>(
            tag ^ static_cast<uint8_t>((a >> ((i % 8U) * 8U)) & 0xFFU) ^
            static_cast<uint8_t>((b >> ((i % 8U) * 8U)) & 0xFFU) ^
            static_cast<uint8_t>(i & 0xFFU));
    }
    return out;
}

inline std::unique_ptr<aries::Database> openDatabase(
    const std::string& directory, aries::CrashController* crash = nullptr,
    bool fsync = false) {
    aries::DatabaseConfig config;
    config.directory = directory;
    config.fsync = fsync;
    config.crash = crash;
    return aries::Database::open(config);
}

// Declarative crash schedule: crashes on the `occurrence`-th event matching a
// point (and optional log type). Installed as the controller hook.
class CrashPlan {
public:
    struct Rule {
        aries::CrashPoint point;
        uint64_t occurrence;
        std::optional<aries::LogType> type;
        uint64_t seen = 0;
    };

    void crashOn(aries::CrashPoint point, uint64_t occurrence,
                 std::optional<aries::LogType> type = std::nullopt) {
        rules_.push_back(Rule{point, occurrence, type, 0});
    }

    void install(aries::CrashController& controller) {
        controller.setHook([this](const aries::CrashEvent& event) {
            for (Rule& rule : rules_) {
                if (rule.point != event.point) continue;
                if (rule.type.has_value() && *rule.type != event.type) continue;
                ++rule.seen;
                if (rule.seen == rule.occurrence) {
                    fired_ = true;
                    throw aries::InjectedCrash(
                        "scheduled crash at " +
                            std::to_string(static_cast<int>(event.point)) +
                            " seq=" + std::to_string(event.seq),
                        event);
                }
            }
        });
    }

    bool fired() const noexcept { return fired_; }

private:
    std::vector<Rule> rules_;
    bool fired_ = false;
};

// Opens a fresh engine on the directory with the plan's controller and runs
// full recovery. Returns true if the scheduled InjectedCrash escaped. The
// engine is destroyed before the caller reopens the directory.
inline bool recoverWithPlan(const std::string& directory, CrashPlan& plan,
                            bool fsync = false) {
    aries::CrashController controller;
    plan.install(controller);
    auto db = openDatabase(directory, &controller, fsync);
    bool crashed = false;
    try {
        (void)db->recover();
    } catch (const aries::InjectedCrash&) {
        crashed = true;
    }
    return crashed;
}

// Runs `fn` with a fresh CrashPlan/controller; returns true if the scheduled
// InjectedCrash escaped. The engine instance must be destroyed by the caller
// before reopening the directory.
template <typename Fn>
bool runWithCrashPlan(const std::string& directory, CrashPlan& plan,
                      Fn&& fn) {
    aries::CrashController controller;
    plan.install(controller);
    auto db = openDatabase(directory, &controller, false);
    bool crashed = false;
    try {
        fn(*db);
    } catch (const aries::InjectedCrash&) {
        crashed = true;
    }
    return crashed;
}

// Reads every WAL record directly from disk (independent of an open Database).
inline std::vector<aries::LogRecord> readWal(const std::string& directory) {
    return aries::scanWalFile(directory + "/wal.log");
}

inline std::vector<uint8_t> readPageFileBytes(const std::string& directory,
                                             aries::PageId page) {
    aries::PageFile file(directory + "/pages.dat", false);
    return file.read(page);
}

// Checks every CLR in a scanned WAL for the core ARIES chain invariants:
//  - the compensated record is an UPDATE of the same transaction/page/slot;
//  - CLR.undo_next_lsn equals that UPDATE's prev_lsn;
//  - the CLR restore image equals the UPDATE before image.
inline std::vector<std::string> clrChainErrors(
    const std::vector<aries::LogRecord>& records) {
    std::vector<std::string> errors;
    std::unordered_map<aries::Lsn, const aries::LogRecord*> by_lsn;
    for (const aries::LogRecord& record : records) {
        by_lsn.emplace(record.lsn, &record);
    }
    for (const aries::LogRecord& clr : records) {
        if (clr.type != aries::LogType::Clr) continue;
        auto it = by_lsn.find(clr.compensated_lsn);
        if (it == by_lsn.end()) {
            errors.push_back("CLR " + std::to_string(clr.lsn) +
                             " compensates missing LSN " +
                             std::to_string(clr.compensated_lsn));
            continue;
        }
        const aries::LogRecord& upd = *it->second;
        if (upd.type != aries::LogType::Update) {
            errors.push_back("CLR " + std::to_string(clr.lsn) +
                             " compensates non-UPDATE");
        }
        if (upd.txid != clr.txid) {
            errors.push_back("CLR " + std::to_string(clr.lsn) +
                             " txid mismatch");
        }
        if (upd.page_id != clr.page_id || upd.slot_id != clr.slot_id) {
            errors.push_back("CLR " + std::to_string(clr.lsn) +
                             " page/slot mismatch");
        }
        if (clr.undo_next_lsn != upd.prev_lsn) {
            errors.push_back("CLR " + std::to_string(clr.lsn) +
                             " undo_next_lsn=" +
                             std::to_string(clr.undo_next_lsn) +
                             " but UPDATE prev_lsn=" +
                             std::to_string(upd.prev_lsn));
        }
        if (clr.before != upd.before) {
            errors.push_back("CLR " + std::to_string(clr.lsn) +
                             " restore image != UPDATE before image");
        }
    }
    return errors;
}

// Counts distinct UPDATE records per transaction in LSN order.
inline std::vector<aries::LogRecord> updateRecords(
    const std::vector<aries::LogRecord>& records) {
    std::vector<aries::LogRecord> result;
    for (const aries::LogRecord& record : records) {
        if (record.type == aries::LogType::Update) result.push_back(record);
    }
    return result;
}

}  // namespace aries_test

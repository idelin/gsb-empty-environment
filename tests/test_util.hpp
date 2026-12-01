#pragma once

#include "tailer/tailer.hpp"

#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <unistd.h>

namespace testutil {

namespace fs = std::filesystem;

inline std::string tempBase() {
    if (const char* tmp = std::getenv("TMPDIR"); tmp != nullptr && *tmp != '\0') {
        return std::string(tmp);
    }
    std::error_code ec;
    fs::path fallback = fs::current_path(ec) / ".tailer-test-tmp";
    fs::create_directories(fallback, ec);
    return fallback.string();
}

class TempDir {
public:
    explicit TempDir(const std::string& prefix) {
        static unsigned long long counter = 0;
        ++counter;
        path_ = fs::path(tempBase()) /
                (prefix + "-" + std::to_string(::getpid()) + "-" +
                 std::to_string(counter));
        fs::create_directories(path_);
    }

    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    std::string str() const { return path_.string(); }
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

inline void writeFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot write file: " + path);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) throw std::runtime_error("write failed: " + path);
}

inline void appendFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::app);
    if (!out) throw std::runtime_error("cannot append file: " + path);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!out) throw std::runtime_error("append failed: " + path);
}

inline std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read file: " + path);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

/// Fetch every batch currently sitting in the output ring.
inline std::vector<tailer::Batch> drainBatches(tailer::Tailer& tailer) {
    std::vector<tailer::Batch> batches;
    tailer::Batch batch;
    while (tailer.fetchBatch(batch)) batches.push_back(batch);
    return batches;
}

/// One deterministic driving cycle: poll (drains available bytes), explicit
/// EOF flush of the trailing event, then collect all deliverable batches.
inline std::vector<tailer::Batch> cycle(tailer::Tailer& tailer) {
    tailer.poll();
    tailer.flushPending();
    return drainBatches(tailer);
}

/// Flatten batches into their event texts in delivery order.
inline std::vector<std::string> eventTexts(const std::vector<tailer::Batch>& batches) {
    std::vector<std::string> texts;
    for (const tailer::Batch& batch : batches) {
        for (const tailer::LogEvent& event : batch.events) texts.push_back(event.text);
    }
    return texts;
}

/// Build a parser config with the timestamp first-line rule and Java stack
/// continuation markers.
inline tailer::ParserConfig stackParserConfig(std::size_t maxEventBytes = 1u << 20,
                                              std::uint64_t flushTimeoutMs = 1000) {
    tailer::ParserConfig cfg;
    cfg.indentContinuation = true;
    cfg.continuationPrefixes = {"Caused by:", "Suppressed:", "\tat ", "\t... "};
    cfg.maxEventBytes = maxEventBytes;
    cfg.flushTimeoutMs = flushTimeoutMs;
    return cfg;
}

/// One deterministic single-line log record carrying a parseable token id.
inline std::string tokenLine(int index, const std::string& tag) {
    char padded[8];
    std::snprintf(padded, sizeof(padded), "%04d", index);
    return std::string("2026-12-02 10:00:00 ") + tag + " TOKEN-" + padded +
           " padding-padding-padding-padding-padding\n";
}

inline std::string tokenContent(int index, const std::string& tag) {
    std::string line = tokenLine(index, tag);
    if (!line.empty() && line.back() == '\n') line.pop_back();
    return line;
}

/// Extract every TOKEN-#### id from event texts in order.
inline std::vector<int> extractTokens(const std::vector<std::string>& texts,
                                       const std::string& marker = "TOKEN-") {
    std::vector<int> ids;
    for (const std::string& text : texts) {
        std::size_t pos = text.find(marker);
        while (pos != std::string::npos) {
            std::size_t digits = pos + marker.size();
            int value = 0;
            bool any = false;
            while (digits < text.size() && text[digits] >= '0' && text[digits] <= '9') {
                value = value * 10 + (text[digits] - '0');
                ++digits;
                any = true;
            }
            if (any) ids.push_back(value);
            pos = text.find(marker, digits);
        }
    }
    return ids;
}

inline std::vector<int> rangeIds(int begin, int end) {
    std::vector<int> ids;
    for (int i = begin; i < end; ++i) ids.push_back(i);
    return ids;
}

}  // namespace testutil

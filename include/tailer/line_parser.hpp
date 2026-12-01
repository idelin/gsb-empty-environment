#pragma once

#include "tailer/types.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace tailer {

/// One fully merged event produced by the streaming parser. Offsets are
/// absolute file offsets and are exact even when the event text is truncated.
struct ParsedEvent {
    std::string text;
    ByteOffset startOffset = 0;
    ByteOffset endOffset = 0;
    std::uint32_t lineCount = 0;
    bool truncated = false;
};

/// Default first-line rule: a line beginning with a common log timestamp.
/// Supported prefixes: "YYYY-MM-DD HH:MM:SS" and "YYYY-MM-DDTHH:MM:SS",
/// optionally followed by fractional seconds / timezone.
inline bool defaultIsFirstLine(const std::string& line) {
    if (line.size() < 19U) return false;
    auto digits = [&](std::size_t pos, std::size_t count) -> int {
        int value = 0;
        for (std::size_t i = 0; i < count; ++i) {
            char c = line[pos + i];
            if (c < '0' || c > '9') return -1;
            value = value * 10 + (c - '0');
        }
        return value;
    };
    if (digits(0, 4) < 0) return false;
    if (line[4] != '-') return false;
    int month = digits(5, 2);
    if (line[7] != '-') return false;
    int day = digits(8, 2);
    char sep = line[10];
    if (sep != ' ' && sep != 'T' && sep != 't') return false;
    int hour = digits(11, 2);
    if (line[13] != ':') return false;
    int minute = digits(14, 2);
    if (line[16] != ':') return false;
    int second = digits(17, 2);
    if (month < 1 || month > 12 || day < 1 || hour < 0 || hour > 23 ||
        minute < 0 || minute > 59 || second < 0 || second > 59) {
        return false;
    }
    static const int kDaysInMonth[] = {31, 29, 31, 30, 31, 30,
                                       31, 31, 30, 31, 30, 31};
    if (day > kDaysInMonth[month - 1]) return false;
    return true;
}

/// Streaming, chunk-boundary-safe multi-line merger.
///
/// Feed arbitrary byte chunks with their absolute base offset. Complete lines
/// are classified by the first-line rule plus indentation/continuation
/// markers; continuation lines are appended to the open event. A new
/// first-line (or any non-continuation line after an open event) closes the
/// previous event. The parser never loses bytes: offsets always advance over
/// every consumed byte, while event text is bounded by maxEventBytes.
class LineParser {
public:
    explicit LineParser(ParserConfig config = ParserConfig{})
        : config_(std::move(config)) {
        if (!config_.isFirstLine) {
            config_.isFirstLine = [](const std::string& line) {
                return defaultIsFirstLine(line);
            };
        }
        if (config_.maxEventBytes == 0U) config_.maxEventBytes = 1U;
    }

    /// Feed a chunk located at absolute offset @p baseOffset. Returns all
    /// events closed by this chunk.
    std::vector<ParsedEvent> feed(const char* data, std::size_t length,
                                  ByteOffset baseOffset,
                                  std::uint64_t nowMs) {
        std::vector<ParsedEvent> out;
        if (length == 0U) return out;
        lastDataMs_ = nowMs;

        const char* cursor = data;
        std::size_t remaining = length;
        while (remaining > 0U) {
            const char* newline = static_cast<const char*>(
                std::memchr(cursor, '\n', remaining));
            if (newline == nullptr) {
                if (tail_.empty()) tailStart_ = baseOffset + static_cast<ByteOffset>(cursor - data);
                tail_.append(cursor, remaining);
                break;
            }
            std::size_t segmentLength = static_cast<std::size_t>(newline - cursor);
            ByteOffset lineStart;
            std::string line;
            if (tail_.empty()) {
                lineStart = baseOffset + static_cast<ByteOffset>(cursor - data);
                line.assign(cursor, segmentLength);
            } else {
                lineStart = tailStart_;
                line = std::move(tail_);
                tail_.clear();
                line.append(cursor, segmentLength);
            }
            // Normalize CRLF: the '\r' is part of the line payload but not of
            // the logical text; the newline byte still accounts for an offset.
            if (!line.empty() && line.back() == '\r') line.pop_back();
            processCompleteLine(line, lineStart,
                                baseOffset + static_cast<ByteOffset>(newline - data) + 1U,
                                nowMs, out);
            cursor = newline + 1;
            remaining -= segmentLength + 1U;
        }
        return out;
    }

    /// Emit the pending event(s) at EOF / generation boundary.
    std::vector<ParsedEvent> flush(std::uint64_t /*nowMs*/) {
        std::vector<ParsedEvent> out;
        if (hasPendingData()) {
            ParsedEvent event = buildPendingEvent(/*forceCap=*/true);
            out.push_back(std::move(event));
            resetState();
        }
        return out;
    }

    /// Force-flush pending data when flushTimeout elapsed since last byte.
    std::vector<ParsedEvent> tick(std::uint64_t nowMs) {
        if (hasPendingData() && nowMs >= lastDataMs_ + config_.flushTimeoutMs) {
            return flush(nowMs);
        }
        return {};
    }

    void reset() { resetState(); }

    bool hasPending() const { return hasPendingData(); }

    std::size_t pendingBytes() const {
        return eventText_.size() + (eventText_.empty() ? 0U : 1U) + tail_.size();
    }

    const ParserConfig& config() const { return config_; }

private:
    bool hasPendingData() const { return haveEvent_ || !tail_.empty(); }

    bool matchesContinuation(const std::string& line) const {
        if (config_.indentContinuation && !line.empty() &&
            (line.front() == ' ' || line.front() == '\t')) {
            return true;
        }
        for (const std::string& prefix : config_.continuationPrefixes) {
            if (!prefix.empty() && line.compare(0, prefix.size(), prefix) == 0) {
                return true;
            }
        }
        return false;
    }

    void processCompleteLine(const std::string& line, ByteOffset lineStart,
                             ByteOffset lineEnd, std::uint64_t nowMs,
                             std::vector<ParsedEvent>& out) {
        (void)nowMs;
        bool firstLine = config_.isFirstLine(line);
        bool continuation = matchesContinuation(line);
        bool opensNewEvent = firstLine && !continuation;

        if (haveEvent_ && opensNewEvent) {
            out.push_back(buildCurrentEvent());
            resetEventOnly();
        }

        if (!haveEvent_) {
            startEvent(line, lineStart, lineEnd);
        } else if (continuation) {
            appendLine(line, lineEnd, out);
        } else {
            // Non-continuation line that is not a recognized first line: close
            // the current event and treat the line as a standalone event so no
            // physical line is ever lost.
            out.push_back(buildCurrentEvent());
            resetEventOnly();
            startEvent(line, lineStart, lineEnd);
        }
    }

    void startEvent(const std::string& line, ByteOffset lineStart,
                    ByteOffset lineEnd) {
        haveEvent_ = true;
        eventStart_ = lineStart;
        eventEnd_ = lineEnd;
        eventLines_ = 1;
        eventTruncated_ = false;
        eventText_.clear();
        if (line.size() > config_.maxEventBytes) {
            eventText_.append(line, 0, config_.maxEventBytes);
            eventTruncated_ = true;
        } else {
            eventText_ = line;
        }
    }

    void appendLine(const std::string& line, ByteOffset lineEnd,
                    std::vector<ParsedEvent>& out) {
        std::size_t separator = eventText_.empty() ? 0U : 1U;
        std::size_t needed = eventText_.size() + separator + line.size();
        if (needed > config_.maxEventBytes) {
            // Cap reached: close the current event at the boundary and start a
            // fresh event with the overflowing line.
            ByteOffset nextLineStart = eventEnd_;
            out.push_back(buildCurrentEvent());
            resetEventOnly();
            startEvent(line, nextLineStart, lineEnd);
            // A single line longer than the cap is hard-cut and immediately
            // emitted so no event can ever exceed the byte budget.
            if (eventTruncated_) {
                out.push_back(buildCurrentEvent());
                resetEventOnly();
            }
            return;
        }
        if (!eventText_.empty()) eventText_.push_back('\n');
        eventText_ += line;
        eventEnd_ = lineEnd;
        ++eventLines_;
    }

    ParsedEvent buildCurrentEvent() {
        ParsedEvent event;
        event.text = std::move(eventText_);
        event.startOffset = eventStart_;
        event.endOffset = eventEnd_;
        event.lineCount = eventLines_;
        event.truncated = eventTruncated_;
        eventText_.clear();
        return event;
    }

    ParsedEvent buildPendingEvent(bool forceCap) {
        ParsedEvent event;
        event.startOffset = haveEvent_ ? eventStart_ : tailStart_;
        event.lineCount = eventLines_ + (tail_.empty() ? 0U : 1U);
        event.truncated = eventTruncated_;
        event.text = std::move(eventText_);
        if (!tail_.empty()) {
            if (!event.text.empty()) event.text.push_back('\n');
            std::string fragment = std::move(tail_);
            if (forceCap && event.text.size() + fragment.size() > config_.maxEventBytes) {
                std::size_t room = config_.maxEventBytes - event.text.size();
                if (room >= fragment.size()) {
                    event.text += fragment;
                } else {
                    event.text.append(fragment, 0, room);
                    event.truncated = true;
                }
            } else {
                event.text += fragment;
            }
            event.endOffset = tailStart_ + static_cast<ByteOffset>(fragment.size());
        } else {
            event.endOffset = eventEnd_;
        }
        return event;
    }

    void resetEventOnly() {
        haveEvent_ = false;
        eventText_.clear();
        eventStart_ = 0;
        eventEnd_ = 0;
        eventLines_ = 0;
        eventTruncated_ = false;
    }

    void resetState() {
        resetEventOnly();
        tail_.clear();
        tailStart_ = 0;
        lastDataMs_ = 0;
    }

    ParserConfig config_;
    std::string tail_;
    ByteOffset tailStart_ = 0;
    std::string eventText_;
    ByteOffset eventStart_ = 0;
    ByteOffset eventEnd_ = 0;
    std::uint32_t eventLines_ = 0;
    bool eventTruncated_ = false;
    bool haveEvent_ = false;
    std::uint64_t lastDataMs_ = 0;
};

}  // namespace tailer

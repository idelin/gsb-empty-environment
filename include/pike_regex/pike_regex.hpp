#ifndef PIKE_REGEX_PIKE_REGEX_HPP
#define PIKE_REGEX_PIKE_REGEX_HPP

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pike_regex {

inline constexpr std::size_t kNpos = static_cast<std::size_t>(-1);

struct Span {
    std::size_t begin = kNpos;
    std::size_t end = kNpos;

    bool matched() const noexcept { return begin != kNpos && end != kNpos; }
    std::size_t length() const noexcept { return matched() ? end - begin : 0; }
};

struct Match {
    bool found = false;
    std::size_t begin = 0;
    std::size_t end = 0;

    /// Capturing groups 1..N. Index 0 is the complete match.
    std::vector<Span> groups;

    Span span(std::size_t group = 0) const noexcept {
        if (group == 0) return Span{begin, end};
        if (group - 1 < groups.size()) return groups[group - 1];
        return Span{};
    }

    std::string_view text(std::string_view source, std::size_t group = 0) const {
        const Span s = span(group);
        if (!s.matched() || s.end > source.size()) return {};
        return source.substr(s.begin, s.end - s.begin);
    }

    bool group_matched(std::size_t group) const noexcept {
        return group > 0 && group - 1 < groups.size() && groups[group - 1].matched();
    }
};

struct Options {
    /// When true, '^' and '$' also match at newline boundaries (multiline mode).
    bool line_anchors = false;

    /// If false, '.' does not match '\n'.
    bool dot_matches_newline = false;
};

class Regex {
public:
    Regex() = default;
    Regex(std::string pattern, Options options = Options{});

    bool valid() const noexcept;
    const std::string& error() const noexcept;
    const std::string& pattern() const noexcept;
    std::size_t capture_count() const noexcept;

    /// Leftmost-first search beginning at @p start.
    bool search(std::string_view text, Match& result, std::size_t start = 0) const;

    /// Match the complete text against the pattern (both ends anchored).
    bool full_match(std::string_view text, Match& result) const;

    bool is_match(std::string_view text) const;

    /// Non-overlapping leftmost matches. Zero-width matches advance by one byte.
    std::vector<Match> find_all(std::string_view text) const;

    /// Convenience overload returning an empty Match when no match exists.
    Match search(std::string_view text, std::size_t start = 0) const;
    Match full_match(std::string_view text) const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace pike_regex

#endif  // PIKE_REGEX_PIKE_REGEX_HPP

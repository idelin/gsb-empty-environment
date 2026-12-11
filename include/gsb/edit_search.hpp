#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gsb {

struct Match {
    std::uint32_t first = 0;
    std::uint32_t second = 0;
    std::uint32_t distance = 0;

    friend bool operator==(const Match&, const Match&) = default;
};

class EditDistanceSearch {
public:
    // The input span must remain valid for every query on this object.
    EditDistanceSearch(std::span<const std::string> strings,
                       std::uint32_t max_distance);

    [[nodiscard]] std::uint32_t max_distance() const noexcept {
        return max_distance_;
    }

    [[nodiscard]] std::size_t size() const noexcept {
        return strings_.size();
    }

    // Returns all unordered index pairs in lexicographically ascending order.
    [[nodiscard]] std::vector<Match> find_all() const;

    // Streaming variant. Pairs are emitted in original-index lexicographic
    // order without materializing the complete result set.
    void for_each(const std::function<void(std::uint32_t,
                                           std::uint32_t,
                                           std::uint32_t)>& visitor) const;

private:
    std::span<const std::string> strings_;
    std::uint32_t max_distance_ = 0;
};

// Exact Levenshtein distance with a cutoff. Returns cutoff + 1 when the true
// distance is greater than cutoff.
[[nodiscard]] std::uint32_t levenshtein_distance(std::string_view a,
                                                 std::string_view b,
                                                 std::uint32_t cutoff);

// Convenience wrapper.
[[nodiscard]] std::vector<Match> find_similar_pairs(
    std::span<const std::string> strings,
    std::uint32_t max_distance);

// Named aliases kept intentionally small and inline for easy integration.
inline std::vector<Match> find_all_pairs(
    std::span<const std::string> strings,
    std::uint32_t max_distance) {
    return find_similar_pairs(strings, max_distance);
}

inline std::vector<Match> search_similar_pairs(
    std::span<const std::string> strings,
    std::uint32_t max_distance) {
    return find_similar_pairs(strings, max_distance);
}

}  // namespace gsb

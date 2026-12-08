#ifndef TOKEN_SUFFIX_ARRAY_SACA_CORE_HPP
#define TOKEN_SUFFIX_ARRAY_SACA_CORE_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace token_suffix_array {

#ifndef TSA_RADIX_LIMIT
#define TSA_RADIX_LIMIT 0u
#endif

struct BuildResult {
    std::uint32_t* rank;
    std::uint32_t* lcp_buffer;
    bool lcp_ready;
};

namespace detail {

inline std::uint32_t second_key(
    std::uint32_t position,
    std::size_t prefix,
    const std::uint32_t* rank,
    std::size_t n) {
    const std::size_t next = static_cast<std::size_t>(position) + prefix;
    if (next >= n) return 0;
    return rank[next] + 1;
}

inline void radix_sort_pairs(
    std::size_t n,
    std::uint32_t* sa,
    std::uint32_t* scratch,
    const std::uint32_t* rank,
    std::size_t prefix,
    std::uint32_t classes,
    std::vector<std::uint32_t>& counts) {
    counts.resize(static_cast<std::size_t>(classes) + 1);

    std::fill(counts.begin(), counts.end(), 0);
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t key = detail::second_key(sa[i], prefix, rank, n);
        ++counts[key];
    }
    std::uint32_t offset = 0;
    for (std::uint32_t key = 0; key <= classes; ++key) {
        const std::uint32_t count = counts[key];
        counts[key] = offset;
        offset += count;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t key = detail::second_key(sa[i], prefix, rank, n);
        scratch[counts[key]++] = sa[i];
    }

    std::fill(counts.begin(), counts.end(), 0);
    for (std::size_t i = 0; i < n; ++i) {
        ++counts[rank[scratch[i]] + 1];
    }
    offset = 0;
    for (std::uint32_t key = 0; key <= classes; ++key) {
        const std::uint32_t count = counts[key];
        counts[key] = offset;
        offset += count;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t key = rank[scratch[i]] + 1;
        sa[counts[key]++] = scratch[i];
    }
}

}  // namespace detail

template <typename GetToken>
BuildResult build_suffix_array(
    std::size_t n,
    const GetToken& get_token,
    std::uint32_t* sa,
    std::uint32_t* work_a,
    std::uint32_t* work_b) {
    BuildResult result{nullptr, nullptr, false};
    if (n == 0) return result;

    if (n == 1) {
        sa[0] = 0;
        work_a[0] = 0;
        result.lcp_buffer = work_a;
        result.lcp_ready = true;
        return result;
    }

    const std::uint32_t first = get_token(0);
    bool all_equal = true;
    for (std::size_t i = 1; i < n; ++i) {
        if (get_token(static_cast<std::uint32_t>(i)) != first) {
            all_equal = false;
            break;
        }
    }

    if (all_equal) {
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t position = static_cast<std::uint32_t>(n - 1 - i);
            sa[i] = position;
            work_a[i] = i == 0 ? 0 : static_cast<std::uint32_t>(n - 1 - position);
        }
        result.lcp_buffer = work_a;
        result.lcp_ready = true;
        return result;
    }

    for (std::size_t i = 0; i < n; ++i) {
        sa[i] = static_cast<std::uint32_t>(i);
    }

    std::sort(sa, sa + n, [&](std::uint32_t left, std::uint32_t right) {
        return get_token(left) < get_token(right);
    });

    std::uint32_t* rank = work_a;
    std::uint32_t* scratch = work_b;
    std::uint32_t classes = 1;
    rank[sa[0]] = 0;
    for (std::size_t i = 1; i < n; ++i) {
        if (get_token(sa[i - 1]) != get_token(sa[i])) ++classes;
        rank[sa[i]] = classes - 1;
    }

    std::size_t prefix = 1;
    std::vector<std::uint32_t> counts;
    while (classes < n) {
        if (classes <= TSA_RADIX_LIMIT) {
            detail::radix_sort_pairs(
                n, sa, scratch, rank, prefix, classes, counts);
        } else {
            std::sort(sa, sa + n, [&](std::uint32_t left, std::uint32_t right) {
                const std::uint32_t left_first = rank[left];
                const std::uint32_t right_first = rank[right];
                if (left_first != right_first) return left_first < right_first;
                return detail::second_key(left, prefix, rank, n)
                    < detail::second_key(right, prefix, rank, n);
            });
        }

        scratch[sa[0]] = 0;
        std::uint32_t new_classes = 1;
        for (std::size_t i = 1; i < n; ++i) {
            const std::uint32_t previous = sa[i - 1];
            const std::uint32_t current = sa[i];
            const bool differs =
                rank[previous] != rank[current]
                || detail::second_key(previous, prefix, rank, n)
                    != detail::second_key(current, prefix, rank, n);
            if (differs) ++new_classes;
            scratch[current] = new_classes - 1;
        }
        classes = new_classes;
        std::swap(rank, scratch);
        prefix <<= 1;
    }

    result.rank = rank;
    result.lcp_buffer = scratch;
    return result;
}

template <typename GetToken>
void compute_lcp(
    std::size_t n,
    const GetToken& get_token,
    const std::uint32_t* sa,
    const std::uint32_t* rank,
    std::uint32_t* lcp) {
    if (n == 0) return;
    lcp[0] = 0;
    std::size_t common = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t suffix_rank = rank[i];
        if (suffix_rank == 0) {
            common = 0;
            continue;
        }
        const std::uint32_t other = sa[suffix_rank - 1];
        while (i + common < n
               && static_cast<std::size_t>(other) + common < n
               && get_token(static_cast<std::uint32_t>(i + common))
                   == get_token(static_cast<std::uint32_t>(other + common))) {
            ++common;
        }
        lcp[suffix_rank] = static_cast<std::uint32_t>(common);
        if (common != 0) --common;
    }
}

}  // namespace token_suffix_array

#endif

#include "gsb/edit_search.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>
#include <utility>

namespace gsb {
namespace {

constexpr std::uint32_t kInf = 0x3fff;
constexpr std::uint64_t kHashBase = 0x9e3779b185ebca87ULL;
constexpr std::uint64_t kHashMul1 = 0xff51afd7ed558ccdULL;
constexpr std::uint64_t kHashMul2 = 0xc4ceb9fe1a85ec53ULL;

std::uint64_t hash_bytes(std::string_view value) noexcept {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : value) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    h ^= static_cast<std::uint64_t>(value.size()) * kHashBase;
    h ^= h >> 29;
    return h;
}

std::uint32_t mix32(std::uint64_t x) noexcept {
    x ^= x >> 33;
    x *= kHashMul1;
    x ^= x >> 33;
    x *= kHashMul2;
    x ^= x >> 33;
    return static_cast<std::uint32_t>(x);
}

void radix_sort_by_high32(std::vector<std::uint64_t>& values) {
    if (values.size() < 2) {
        return;
    }
    std::vector<std::uint64_t> scratch(values.size());
    std::array<std::uint32_t, 65536> counts{};
    for (unsigned shift : {32U, 48U}) {
        counts.fill(0);
        for (std::uint64_t value : values) {
            ++counts[(value >> shift) & 0xffffU];
        }
        std::uint32_t sum = 0;
        for (std::uint32_t& count : counts) {
            const std::uint32_t current = count;
            count = sum;
            sum += current;
        }
        for (std::uint64_t value : values) {
            const auto bucket =
                static_cast<std::uint32_t>((value >> shift) & 0xffffU);
            scratch[counts[bucket]++] = value;
        }
        values.swap(scratch);
    }
}

std::uint32_t exact_distance(std::string_view a,
                             std::string_view b,
                             std::uint32_t cutoff) {
    if (a == b) {
        return 0;
    }
    if (a.size() > b.size()) {
        std::swap(a, b);
    }
    if (b.size() - a.size() > cutoff) {
        return cutoff + 1;
    }

    std::size_t prefix = 0;
    const std::size_t common =
        std::min<std::size_t>(a.size(), b.size());
    while (prefix < common && a[prefix] == b[prefix]) {
        ++prefix;
    }
    a.remove_prefix(prefix);
    b.remove_prefix(prefix);

    std::size_t suffix = 0;
    while (suffix < a.size() && suffix < b.size() &&
           a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
        ++suffix;
    }
    a.remove_suffix(suffix);
    b.remove_suffix(suffix);

    if (a.empty()) {
        return b.size() <= cutoff
                   ? static_cast<std::uint32_t>(b.size())
                   : cutoff + 1;
    }
    if (b.size() - a.size() > cutoff) {
        return cutoff + 1;
    }

    const std::size_t m = a.size();
    const std::size_t n = b.size();
    std::vector<std::uint16_t> previous(n + 1, kInf);
    std::vector<std::uint16_t> current(n + 1, kInf);

    const std::size_t initial_hi = std::min<std::size_t>(n, cutoff);
    for (std::size_t j = 0; j <= initial_hi; ++j) {
        previous[j] = static_cast<std::uint16_t>(j);
    }

    for (std::size_t i = 1; i <= m; ++i) {
        const std::size_t lo =
            i > cutoff ? i - cutoff : 0;
        const std::size_t hi =
            std::min<std::size_t>(n, i + cutoff);
        const std::size_t previous_lo =
            (i - 1) > cutoff ? (i - 1) - cutoff : 0;
        const std::size_t previous_hi =
            std::min<std::size_t>(n, (i - 1) + cutoff);

        if (lo == 0) {
            current[0] = static_cast<std::uint16_t>(i);
        } else {
            current[lo - 1] = kInf;
        }

        std::uint16_t row_min = kInf;
        for (std::size_t j = lo; j <= hi; ++j) {
            std::uint16_t value;
            if (j == 0) {
                value = static_cast<std::uint16_t>(i);
            } else {
                const std::uint16_t deletion =
                    j <= previous_hi ? previous[j] : kInf;
                const std::uint16_t substitution =
                    (j - 1 >= previous_lo ? previous[j - 1] : kInf);
                const std::uint16_t insertion = current[j - 1];
                const std::uint16_t diagonal =
                    static_cast<std::uint16_t>(
                        substitution +
                        (a[i - 1] == b[j - 1] ? 0U : 1U));
                value = std::min({static_cast<std::uint16_t>(deletion + 1),
                                  static_cast<std::uint16_t>(insertion + 1),
                                  diagonal});
            }
            current[j] = value;
            row_min = std::min(row_min, value);
        }
        if (row_min > cutoff) {
            return cutoff + 1;
        }
        previous.swap(current);
    }

    return previous[n] <= cutoff ? previous[n] : cutoff + 1;
}

bool shares_exact_piece(std::string_view a,
                        std::string_view b,
                        std::uint32_t max_distance) noexcept {
    if (a.size() < static_cast<std::size_t>(max_distance) + 1) {
        return true;
    }
    const std::uint32_t pieces = max_distance + 1;
    const std::size_t base = a.size() / pieces;
    const std::size_t extra = a.size() % pieces;
    std::size_t offset = 0;
    for (std::uint32_t piece = 0; piece < pieces; ++piece) {
        const std::size_t length = base + (piece < extra ? 1U : 0U);
        if (b.find(a.substr(offset, length)) != std::string_view::npos) {
            return true;
        }
        offset += length;
    }
    return false;
}

struct Grouping {
    std::vector<std::uint64_t> hashes;
    std::vector<std::uint32_t> group_of;
    std::vector<std::uint32_t> representative;
    std::vector<std::uint32_t> members;
    std::vector<std::uint32_t> member_start;
    std::vector<std::uint32_t> group_size;
    std::vector<std::uint32_t> group_length;
};

Grouping group_identical_strings(std::span<const std::string> strings) {
    const std::size_t n = strings.size();
    Grouping result;
    result.hashes.resize(n);
    result.group_of.resize(n);

    for (std::size_t i = 0; i < n; ++i) {
        result.hashes[i] = hash_bytes(strings[i]);
    }

    std::vector<std::uint32_t> order(n);
    for (std::size_t i = 0; i < n; ++i) {
        order[i] = static_cast<std::uint32_t>(i);
    }
    std::sort(order.begin(), order.end(),
              [&](std::uint32_t lhs, std::uint32_t rhs) {
                  if (result.hashes[lhs] != result.hashes[rhs]) {
                      return result.hashes[lhs] < result.hashes[rhs];
                  }
                  if (strings[lhs].size() != strings[rhs].size()) {
                      return strings[lhs].size() < strings[rhs].size();
                  }
                  return strings[lhs] < strings[rhs];
              });

    for (std::uint32_t index : order) {
        const bool starts_group =
            result.representative.empty() ||
            result.hashes[index] !=
                result.hashes[result.representative.back()] ||
            strings[index] != strings[result.representative.back()];
        if (starts_group) {
            const auto group = static_cast<std::uint32_t>(
                result.representative.size());
            result.representative.push_back(index);
            result.group_length.push_back(
                static_cast<std::uint32_t>(strings[index].size()));
            result.group_size.push_back(0);
            result.group_of[index] = group;
        } else {
            result.group_of[index] =
                static_cast<std::uint32_t>(result.representative.size() - 1);
        }
    }

    const std::size_t groups = result.representative.size();
    result.member_start.assign(groups + 1, 0);
    for (std::uint32_t group : result.group_of) {
        ++result.member_start[group + 1];
    }
    for (std::size_t g = 0; g < groups; ++g) {
        result.member_start[g + 1] += result.member_start[g];
        result.group_size[g] =
            result.member_start[g + 1] - result.member_start[g];
    }

    result.members.resize(n);
    std::vector<std::uint32_t> cursor = result.member_start;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t group = result.group_of[i];
        result.members[cursor[group]++] = i;
    }
    return result;
}

struct GroupMatch {
    std::uint32_t first;
    std::uint32_t second;
    std::uint32_t distance;
};

struct QGramIndex {
    struct Posting {
        std::uint32_t value = 0;
        std::uint32_t next = 0;
    };

    static constexpr std::uint32_t kEmpty =
        std::numeric_limits<std::uint32_t>::max();

    std::vector<std::uint64_t> entries;
    std::vector<std::uint64_t> slots;
    std::vector<Posting> postings;
    std::vector<std::uint64_t> bloom;
    std::uint32_t mask = 0;
    std::uint64_t bloom_bits = 0;
    bool has_positions = false;
    bool use_hash = false;

    void reserve(std::size_t entry_count, bool hash_mode) {
        use_hash = hash_mode;
        if (use_hash) {
            const std::size_t wanted = std::max<std::size_t>(
                16, entry_count + entry_count / 6 + 1);
            const std::size_t capacity = std::bit_ceil(wanted);
            slots.assign(capacity,
                         static_cast<std::uint64_t>(kEmpty) << 32);
            mask = static_cast<std::uint32_t>(capacity - 1);
            postings.reserve(entry_count);
        } else {
            entries.reserve(entry_count);
            bloom_bits = std::max<std::uint64_t>(64, entry_count * 16);
        }
    }

    void insert(std::uint32_t key, std::uint32_t value) {
        if (!use_hash) {
            entries.push_back(
                (static_cast<std::uint64_t>(key) << 32) | value);
            return;
        }
        std::uint32_t position = mix32(key) & mask;
        while (true) {
            std::uint64_t slot = slots[position];
            const std::uint32_t head =
                static_cast<std::uint32_t>(slot >> 32);
            if (head == kEmpty) {
                const std::uint32_t next =
                    static_cast<std::uint32_t>(postings.size());
                slots[position] =
                    (static_cast<std::uint64_t>(next) << 32) | key;
                postings.push_back({value, kEmpty});
                return;
            }
            if (static_cast<std::uint32_t>(slot) == key) {
                const std::uint32_t next =
                    static_cast<std::uint32_t>(postings.size());
                postings.push_back({value, head});
                slots[position] =
                    (static_cast<std::uint64_t>(next) << 32) | key;
                return;
            }
            position = (position + 1) & mask;
        }
    }

    void finalize() {
        if (use_hash) {
            return;
        }
        radix_sort_by_high32(entries);
        bloom.assign(
            static_cast<std::size_t>((bloom_bits + 63) / 64), 0);
        for (std::uint64_t entry : entries) {
            set_bloom(static_cast<std::uint32_t>(entry >> 32));
        }
    }

    void set_bloom(std::uint32_t key) noexcept {
        for_each_bloom_bit(key, [&](std::uint64_t bit) {
            bloom[bit >> 6] |= std::uint64_t{1} << (bit & 63);
        });
    }

    [[nodiscard]] bool maybe_contains(std::uint32_t key) const noexcept {
        if (bloom.empty()) {
            return true;
        }
        bool found = true;
        for_each_bloom_bit(key, [&](std::uint64_t bit) {
            if ((bloom[bit >> 6] & (std::uint64_t{1} << (bit & 63))) == 0) {
                found = false;
            }
        });
        return found;
    }

    [[nodiscard]] std::uint32_t find(std::uint32_t key) const noexcept {
        if (slots.empty()) {
            return kEmpty;
        }
        std::uint32_t position = mix32(key) & mask;
        while (true) {
            const std::uint64_t slot = slots[position];
            const std::uint32_t head =
                static_cast<std::uint32_t>(slot >> 32);
            if (head == kEmpty) {
                return kEmpty;
            }
            if (static_cast<std::uint32_t>(slot) == key) {
                return head;
            }
            position = (position + 1) & mask;
        }
    }

private:
    template <typename Callback>
    void for_each_bloom_bit(std::uint32_t key, Callback&& callback) const {
        const std::uint32_t h1 = mix32(key);
        const std::uint32_t h2 = mix32(key ^ 0x9e3779b9U);
        const std::uint32_t h3 = mix32(key + 0x85ebca6bU);
        const std::uint32_t h4 = mix32(key ^ 0xc2b2ae35U);
        callback(h1 % bloom_bits);
        callback(h2 % bloom_bits);
        callback(h3 % bloom_bits);
        callback(h4 % bloom_bits);
    }
};

class Scanner {
public:
    Scanner(std::span<const std::string> strings,
            std::uint32_t max_distance,
            const Grouping& grouping)
        : strings_(strings),
          max_distance_(max_distance),
          grouping_(grouping),
          group_count_(static_cast<std::uint32_t>(
              grouping.representative.size())) {
        build_items();
    }

    std::vector<GroupMatch> scan() {
        std::vector<GroupMatch> matches;
        for (std::uint32_t group = 0; group < group_count_; ++group) {
            if (grouping_.group_size[group] > 1) {
                matches.push_back({group, group, 0});
            }
        }
        scan_short(matches);
        scan_indexed(matches);
        std::sort(matches.begin(), matches.end(),
                  [](const GroupMatch& lhs, const GroupMatch& rhs) {
                      if (lhs.first != rhs.first) {
                          return lhs.first < rhs.first;
                      }
                      return lhs.second < rhs.second;
                  });
        return matches;
    }

private:
    void build_items() {
        item_group_.reserve(group_count_);
        for (std::uint32_t group = 0; group < group_count_; ++group) {
            item_group_.push_back(group);
        }
        std::sort(item_group_.begin(), item_group_.end(),
                  [&](std::uint32_t lhs, std::uint32_t rhs) {
                      const std::uint32_t left_length =
                          grouping_.group_length[lhs];
                      const std::uint32_t right_length =
                          grouping_.group_length[rhs];
                      if (left_length != right_length) {
                          return left_length < right_length;
                      }
                      return lhs < rhs;
                  });

        std::uint32_t max_length = 0;
        for (std::uint32_t length : grouping_.group_length) {
            max_length = std::max(max_length, length);
        }
        items_by_length_.resize(static_cast<std::size_t>(max_length) + 1);
        for (std::uint32_t item = 0; item < item_group_.size(); ++item) {
            const std::uint32_t length =
                grouping_.group_length[item_group_[item]];
            items_by_length_[length].push_back(item);
        }
    }

    std::string_view representative(std::uint32_t item) const {
        return strings_[grouping_.representative[item_group_[item]]];
    }

    std::uint32_t item_length(std::uint32_t item) const {
        return grouping_.group_length[item_group_[item]];
    }

    void scan_short(std::vector<GroupMatch>& matches) const {
        const std::uint32_t short_limit = max_distance_ + 1;
        const std::uint32_t max_length =
            static_cast<std::uint32_t>(items_by_length_.size() - 1);
        const std::uint32_t reachable =
            std::min(max_length, max_distance_ * 2);

        for (std::uint32_t length = 0;
             length < short_limit && length <= max_length; ++length) {
            for (std::uint32_t first_item : items_by_length_[length]) {
                const std::uint32_t first_group =
                    item_group_[first_item];
                const std::uint32_t upper =
                    std::min<std::uint32_t>(
                        reachable, length + max_distance_);
                for (std::uint32_t other_length = length;
                     other_length <= upper; ++other_length) {
                    for (std::uint32_t second_item :
                         items_by_length_[other_length]) {
                        if (other_length == length &&
                            second_item <= first_item) {
                            continue;
                        }
                        const std::uint32_t second_group =
                            item_group_[second_item];
                        const std::uint32_t distance = exact_distance(
                            representative(first_item),
                            representative(second_item),
                            max_distance_);
                        if (distance <= max_distance_) {
                            matches.push_back(
                                {std::min(first_group, second_group),
                                 std::max(first_group, second_group),
                                 distance});
                        }
                    }
                }
            }
        }
    }

    QGramIndex make_index_for_length(
        std::uint32_t length,
        std::uint32_t q,
        std::uint32_t stride,
        const std::vector<std::uint64_t>& powers) const {
        const auto& items = items_by_length_[length];
        const std::uint32_t starts =
            length >= q ? (length - q) / stride + 1 : 0;
        std::uint64_t entry_count = 0;
        if (starts == 0) {
            return {};
        }
        if (items.size() <=
            std::numeric_limits<std::uint64_t>::max() /
                static_cast<std::uint64_t>(starts)) {
            entry_count =
                static_cast<std::uint64_t>(items.size()) *
                static_cast<std::uint64_t>(starts);
        } else {
            throw std::length_error("q-gram index is too large");
        }

        QGramIndex index;
        index.has_positions =
            length <= 4096 &&
            (items.empty() || items.back() < (1U << 20));
        index.reserve(static_cast<std::size_t>(entry_count), q >= 12);
        for (std::uint32_t item : items) {
            const std::string_view text = representative(item);
            std::uint64_t rolling = 0;
            for (std::uint32_t i = 0; i < q; ++i) {
                rolling = rolling * kHashBase +
                          static_cast<unsigned char>(text[i]) + 1;
            }
            const std::uint32_t key = mix32(rolling);
            index.insert(
                key,
                index.has_positions ? (item << 12) : item);

            for (std::uint32_t start = 1;
                 start + q <= length; ++start) {
                rolling -=
                    (static_cast<std::uint64_t>(
                         static_cast<unsigned char>(
                             text[start - 1])) +
                     1) *
                    powers[q - 1];
                rolling = rolling * kHashBase +
                          static_cast<unsigned char>(
                              text[start + q - 1]) +
                          1;
                if (start % stride == 0) {
                    const std::uint32_t next_key = mix32(rolling);
                    index.insert(
                        next_key,
                        index.has_positions
                            ? (item << 12) | start
                            : item);
                }
            }
        }
        index.finalize();
        return index;
    }

    template <typename Callback>
    void for_posting(std::uint64_t key,
                     std::uint32_t query_position,
                     const QGramIndex& index,
                     Callback&& callback) const {
        if (!index.use_hash) {
            if (!index.maybe_contains(static_cast<std::uint32_t>(key))) {
                return;
            }
            const std::uint64_t begin_key =
                static_cast<std::uint64_t>(key) << 32;
            auto it = std::lower_bound(index.entries.begin(),
                                       index.entries.end(), begin_key);
            const std::uint64_t end_key =
                key == std::numeric_limits<std::uint32_t>::max()
                    ? std::numeric_limits<std::uint64_t>::max()
                    : (static_cast<std::uint64_t>(key) + 1) << 32;
            auto end =
                std::lower_bound(it, index.entries.end(), end_key);
            for (; it != end; ++it) {
                const std::uint32_t value =
                    static_cast<std::uint32_t>(*it);
                const std::uint32_t item =
                    index.has_positions ? (value >> 12) & 0xfffffU
                                        : value;
                if (index.has_positions) {
                    const std::uint32_t position = value & 0xfffU;
                    const std::uint32_t difference =
                        position > query_position
                            ? position - query_position
                            : query_position - position;
                    if (difference > max_distance_) {
                        continue;
                    }
                }
                callback(item);
            }
            return;
        }

        const std::uint32_t head = index.find(
            static_cast<std::uint32_t>(key));
        for (std::uint32_t posting = head;
             posting != QGramIndex::kEmpty;
             posting = index.postings[posting].next) {
            const std::uint32_t value = index.postings[posting].value;
            const std::uint32_t item =
                index.has_positions
                    ? (value >> 12) & 0xfffffU
                    : value;
            if (index.has_positions) {
                const std::uint32_t position = value & 0xfffU;
                const std::uint32_t difference =
                    position > query_position
                        ? position - query_position
                        : query_position - position;
                if (difference > max_distance_) {
                    continue;
                }
            }
            callback(item);
        }
    }

    void scan_indexed(std::vector<GroupMatch>& matches) const {
        const std::uint32_t max_length =
            static_cast<std::uint32_t>(items_by_length_.size() - 1);
        if (max_length < max_distance_ + 1) {
            return;
        }

        std::vector<std::uint16_t> hit_count(items_by_length_.empty()
                                                 ? 0
                                                 : item_group_.size(),
                                             0);
        std::vector<std::uint32_t> touched;
        std::vector<std::uint32_t> candidates;

        std::uint64_t input_bytes = 0;
        for (const std::string& text : strings_) {
            input_bytes += text.size() + sizeof(std::string) + 32;
        }
        constexpr std::uint64_t kMemoryBudget = 440ULL << 20;
        constexpr std::uint64_t kFixedOverhead = 72ULL << 20;
        std::uint32_t block_begin = max_distance_ + 1;
        while (block_begin <= max_length) {
            const std::uint32_t base_q =
                block_begin / (max_distance_ + 1);
            std::uint32_t block_end = block_begin;
            while (block_end < max_length &&
                   (block_end + 1) / (max_distance_ + 1) == base_q) {
                ++block_end;
            }

            const std::uint32_t index_end =
                std::min(max_length, block_end + max_distance_);
            const std::uint64_t bytes_per_entry =
                base_q >= 12 ? 32 : 20;
            std::uint64_t max_index_entries = 2'000'000;
            if (input_bytes + kFixedOverhead < kMemoryBudget) {
                max_index_entries =
                    (kMemoryBudget - input_bytes - kFixedOverhead) /
                    bytes_per_entry;
            }
            max_index_entries = std::clamp<std::uint64_t>(
                max_index_entries, 2'000'000, 14'000'000);
            std::uint32_t stride = 1;
            std::uint32_t q = base_q;
            auto estimate_entries = [&](std::uint32_t candidate_q,
                                        std::uint32_t candidate_stride) {
                std::uint64_t total = 0;
                for (std::uint32_t length = block_begin;
                     length <= index_end; ++length) {
                    if (length < candidate_q) {
                        continue;
                    }
                    const std::uint64_t starts =
                        (length - candidate_q) /
                            candidate_stride +
                        1;
                    const std::uint64_t count =
                        items_by_length_[length].size();
                    if (count >
                        (max_index_entries + 1 - total) / starts) {
                        return max_index_entries + 1;
                    }
                    total += count * starts;
                    if (total > max_index_entries) {
                        return max_index_entries + 1;
                    }
                }
                return total;
            };
            while (estimate_entries(q, stride) > max_index_entries &&
                   stride < base_q) {
                ++stride;
                q = base_q - stride + 1;
            }
            const bool sampled = stride > 1;
            std::vector<std::uint64_t> powers(q + 1, 1);
            for (std::uint32_t i = 1; i <= q; ++i) {
                powers[i] = powers[i - 1] * kHashBase;
            }

            std::vector<QGramIndex> indexes(
                static_cast<std::size_t>(index_end) + 1);
            for (std::uint32_t length = block_begin;
                 length <= index_end; ++length) {
                if (!items_by_length_[length].empty()) {
                    indexes[length] = make_index_for_length(
                        length, q, stride, powers);
                }
            }

            for (std::uint32_t length = block_begin;
                 length <= block_end; ++length) {
                const std::uint32_t query_end =
                    std::min(max_length, length + max_distance_);
                const std::uint32_t threshold =
                    sampled ? 1U
                            : length % (max_distance_ + 1) + 1;

                for (std::uint32_t first_item :
                     items_by_length_[length]) {
                    const std::string_view text =
                        representative(first_item);
                    struct QueryGram {
                        std::uint32_t key;
                        std::uint32_t position;
                    };
                    std::vector<QueryGram> keys;
                    keys.reserve(length - q + 1);
                    std::uint64_t rolling = 0;
                    for (std::uint32_t i = 0; i < q; ++i) {
                        rolling = rolling * kHashBase +
                                  static_cast<unsigned char>(text[i]) + 1;
                    }
                    keys.push_back({mix32(rolling), 0});
                    for (std::uint32_t i = q; i < length; ++i) {
                        rolling -=
                            (static_cast<std::uint64_t>(
                                 static_cast<unsigned char>(
                                     text[i - q])) +
                             1) *
                            powers[q - 1];
                        rolling =
                            rolling * kHashBase +
                            static_cast<unsigned char>(text[i]) + 1;
                        keys.push_back({mix32(rolling), i - q + 1});
                    }

                    touched.clear();
                    candidates.clear();
                    for (std::uint32_t other_length = length;
                         other_length <= query_end; ++other_length) {
                        const auto& index = indexes[other_length];
                        if (index.entries.empty() &&
                            index.postings.empty()) {
                            continue;
                        }
                        for (const QueryGram& query_gram : keys) {
                            for_posting(
                                query_gram.key, query_gram.position, index,
                                [&](std::uint32_t second_item) {
                                    if (other_length == length &&
                                        second_item <= first_item) {
                                        return;
                                    }
                                    std::uint16_t& count =
                                        hit_count[second_item];
                                    if (count >= threshold) {
                                        return;
                                    }
                                    if (count == 0) {
                                        touched.push_back(second_item);
                                    }
                                    ++count;
                                    if (count == threshold) {
                                        candidates.push_back(second_item);
                                    }
                                });
                        }
                    }

                    for (std::uint32_t second_item : candidates) {
                        const std::uint32_t first_group =
                            item_group_[first_item];
                        const std::uint32_t second_group =
                            item_group_[second_item];
                        if (first_group == second_group) {
                            continue;
                        }
                        if (!shares_exact_piece(
                                representative(first_item),
                                representative(second_item),
                                max_distance_)) {
                            continue;
                        }
                        const std::uint32_t distance = exact_distance(
                            representative(first_item),
                            representative(second_item),
                            max_distance_);
                        if (distance <= max_distance_) {
                            matches.push_back(
                                {std::min(first_group, second_group),
                                 std::max(first_group, second_group),
                                 distance});
                        }
                    }
                    for (std::uint32_t item : touched) {
                        hit_count[item] = 0;
                    }
                }
            }

            block_begin = block_end + 1;
        }
    }

    std::span<const std::string> strings_;
    std::uint32_t max_distance_;
    const Grouping& grouping_;
    std::uint32_t group_count_;
    std::vector<std::uint32_t> item_group_;
    std::vector<std::vector<std::uint32_t>> items_by_length_;
};

std::uint64_t expand_group_matches(const Grouping& grouping,
                                   const std::vector<GroupMatch>& matches,
                                   std::uint64_t max_pairs,
                                   std::vector<Match>& output) {
    std::uint64_t total = 0;
    for (const GroupMatch& match : matches) {
        const std::uint64_t left_size =
            grouping.group_size[match.first];
        const std::uint64_t right_size =
            grouping.group_size[match.second];
        std::uint64_t add;
        if (match.first == match.second) {
            add = left_size * (left_size - 1) / 2;
        } else {
            add = left_size * right_size;
        }
        if (add > max_pairs - total) {
            throw std::length_error(
                "result contains more pairs than the output limit");
        }
        total += add;
    }
    output.reserve(static_cast<std::size_t>(total));

    for (const GroupMatch& match : matches) {
        if (match.first == match.second) {
            const std::uint32_t begin = grouping.member_start[match.first];
            const std::uint32_t end =
                grouping.member_start[match.first + 1];
            for (std::uint32_t a = begin; a < end; ++a) {
                for (std::uint32_t b = a + 1; b < end; ++b) {
                    output.push_back(
                        {grouping.members[a], grouping.members[b],
                         match.distance});
                }
            }
            continue;
        }

        const std::uint32_t first_begin =
            grouping.member_start[match.first];
        const std::uint32_t first_end =
            grouping.member_start[match.first + 1];
        const std::uint32_t second_begin =
            grouping.member_start[match.second];
        const std::uint32_t second_end =
            grouping.member_start[match.second + 1];
        for (std::uint32_t a = first_begin; a < first_end; ++a) {
            const std::uint32_t left = grouping.members[a];
            for (std::uint32_t b = second_begin; b < second_end; ++b) {
                const std::uint32_t right = grouping.members[b];
                output.push_back(
                    {std::min(left, right), std::max(left, right),
                     match.distance});
            }
        }
    }
    return total;
}

}  // namespace

std::uint32_t levenshtein_distance(std::string_view a,
                                   std::string_view b,
                                   std::uint32_t cutoff) {
    return exact_distance(a, b, cutoff);
}

EditDistanceSearch::EditDistanceSearch(
    std::span<const std::string> strings,
    std::uint32_t max_distance)
    : strings_(strings),
      max_distance_(max_distance) {
    if (max_distance_ > 15) {
        throw std::invalid_argument(
            "max_distance must be in the range 0..15");
    }
    if (strings_.size() >
        static_cast<std::size_t>(
            std::numeric_limits<std::uint32_t>::max())) {
        throw std::length_error("too many input strings");
    }
}

std::vector<Match> EditDistanceSearch::find_all() const {
    if (strings_.size() < 2) {
        return {};
    }
    const Grouping grouping = group_identical_strings(strings_);
    Scanner scanner(strings_, max_distance_, grouping);
    const std::vector<GroupMatch> group_matches = scanner.scan();

    std::vector<Match> output;
    const std::uint64_t max_entries =
        static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max() / sizeof(Match));
    expand_group_matches(grouping, group_matches, max_entries, output);
    std::sort(output.begin(), output.end(),
              [](const Match& lhs, const Match& rhs) {
                  if (lhs.first != rhs.first) {
                      return lhs.first < rhs.first;
                  }
                  return lhs.second < rhs.second;
              });
    return output;
}

void EditDistanceSearch::for_each(
    const std::function<void(std::uint32_t,
                             std::uint32_t,
                             std::uint32_t)>& visitor) const {
    if (strings_.size() < 2) {
        return;
    }
    const Grouping grouping = group_identical_strings(strings_);
    Scanner scanner(strings_, max_distance_, grouping);
    std::vector<GroupMatch> group_matches = scanner.scan();

    struct Edge {
        std::uint32_t group;
        std::uint32_t distance;
    };
    const std::size_t group_count = grouping.representative.size();
    std::vector<std::uint32_t> edge_start(group_count + 1, 0);
    for (const GroupMatch& match : group_matches) {
        ++edge_start[match.first + 1];
        if (match.first != match.second) {
            ++edge_start[match.second + 1];
        }
    }
    for (std::size_t group = 0; group < group_count; ++group) {
        edge_start[group + 1] += edge_start[group];
    }
    std::vector<Edge> edges(edge_start.back());
    std::vector<std::uint32_t> cursor = edge_start;
    for (const GroupMatch& match : group_matches) {
        edges[cursor[match.first]++] =
            {match.second, match.distance};
        if (match.first != match.second) {
            edges[cursor[match.second]++] =
                {match.first, match.distance};
        }
    }
    std::vector<GroupMatch>().swap(group_matches);

    struct Cursor {
        std::uint32_t value;
        std::uint32_t edge;
        std::uint32_t position;
    };
    struct Greater {
        bool operator()(const Cursor& lhs, const Cursor& rhs) const {
            return lhs.value > rhs.value;
        }
    };
    std::vector<Cursor> heap;

    for (std::uint32_t index = 0; index < strings_.size(); ++index) {
        const std::uint32_t group = grouping.group_of[index];
        const std::uint32_t edge_begin = edge_start[group];
        const std::uint32_t edge_end = edge_start[group + 1];
        if (edge_begin == edge_end) {
            continue;
        }
        heap.clear();
        for (std::uint32_t edge_index = edge_begin;
             edge_index < edge_end; ++edge_index) {
            const std::uint32_t other = edges[edge_index].group;
            const std::uint32_t begin = grouping.member_start[other];
            const std::uint32_t end = grouping.member_start[other + 1];
            const auto* first = grouping.members.data() + begin;
            const auto* last = grouping.members.data() + end;
            const auto* cursor =
                std::lower_bound(first, last, index + 1);
            if (cursor != last) {
                const std::uint32_t position =
                    static_cast<std::uint32_t>(cursor - first);
                heap.push_back(
                    {*cursor, edge_index, position});
                std::push_heap(heap.begin(), heap.end(), Greater{});
            }
        }
        while (!heap.empty()) {
            std::pop_heap(heap.begin(), heap.end(), Greater{});
            Cursor current = heap.back();
            heap.pop_back();
            visitor(index, current.value,
                    edges[current.edge].distance);

            const std::uint32_t other =
                edges[current.edge].group;
            const std::uint32_t begin = grouping.member_start[other];
            const std::uint32_t end = grouping.member_start[other + 1];
            ++current.position;
            if (current.position < end - begin) {
                current.value =
                    grouping.members[begin + current.position];
                heap.push_back(current);
                std::push_heap(heap.begin(), heap.end(), Greater{});
            }
        }
    }
}

std::vector<Match> find_similar_pairs(
    std::span<const std::string> strings,
    std::uint32_t max_distance) {
    return EditDistanceSearch(strings, max_distance).find_all();
}

}  // namespace gsb

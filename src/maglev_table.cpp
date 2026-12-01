#include "maglev/maglev_table.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace maglev {
namespace {

constexpr std::uint32_t kInvalidBackend = std::numeric_limits<std::uint32_t>::max();

constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

[[nodiscard]] std::uint64_t mix64(std::uint64_t value) noexcept {
    value += 0x9E3779B97F4A7C15ULL;
    value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31U);
}

[[nodiscard]] std::uint64_t backend_replica_hash(
    std::string_view backend_id,
    std::uint32_t replica,
    std::uint64_t seed) noexcept {
    std::uint64_t hash = kFnvOffsetBasis ^ seed;
    for (const char character : backend_id) {
        hash ^= static_cast<std::uint64_t>(
            static_cast<std::uint8_t>(static_cast<unsigned char>(character)));
        hash *= kFnvPrime;
    }
    hash ^= static_cast<std::uint64_t>(replica) * 0x9E3779B97F4A7C15ULL;
    return mix64(hash);
}

struct ReplicaCursor {
    std::uint32_t backend_index;
    std::uint32_t offset;
    std::uint32_t skip;
    std::uint64_t next;
};

}  // namespace

MaglevTable::MaglevTable(std::uint32_t table_size)
    : table_size_(table_size), slots_(table_size, kInvalidBackend) {
    if (!is_prime(table_size)) {
        throw std::invalid_argument("Maglev table size must be prime");
    }
}

bool MaglevTable::is_prime(std::uint64_t candidate) noexcept {
    if (candidate < 2U) {
        return false;
    }
    if (candidate == 2U) {
        return true;
    }
    if ((candidate & 1U) == 0U) {
        return false;
    }
    for (std::uint64_t divisor = 3U;
         divisor <= candidate / divisor;
         divisor += 2U) {
        if (candidate % divisor == 0U) {
            return false;
        }
    }
    return true;
}

void MaglevTable::build(const std::vector<Backend>& backends) {
    std::unordered_set<std::string_view> ids;
    ids.reserve(backends.size());

    std::vector<Backend> eligible;
    eligible.reserve(backends.size());
    std::uint64_t total_weight = 0;

    for (const Backend& backend : backends) {
        if (backend.id.empty()) {
            throw std::invalid_argument("backend id must not be empty");
        }
        if (!ids.insert(backend.id).second) {
            throw std::invalid_argument("backend ids must be unique");
        }
        if (backend.accepts_new_connections()) {
            eligible.push_back(backend);
            total_weight += static_cast<std::uint64_t>(backend.weight);
        }
    }

    if (eligible.size() > static_cast<std::size_t>(kInvalidBackend)) {
        throw std::length_error("too many Maglev backends");
    }

    std::sort(eligible.begin(), eligible.end(),
              [](const Backend& lhs, const Backend& rhs) {
                  return lhs.id < rhs.id;
              });

    std::vector<std::uint32_t> slots(table_size_, kInvalidBackend);
    if (total_weight != 0U) {
        const std::uint64_t cursor_limit = static_cast<std::uint64_t>(
            std::vector<ReplicaCursor>().max_size());
        if (total_weight > cursor_limit) {
            throw std::length_error("total backend weight is too large");
        }

        std::vector<ReplicaCursor> cursors;
        cursors.reserve(static_cast<std::size_t>(total_weight));
        const std::uint32_t modulus = table_size_;
        const std::uint32_t skip_modulus = table_size_ - 1U;

        std::uint32_t max_weight = 0;
        for (const Backend& backend : eligible) {
            max_weight = std::max(max_weight, backend.weight);
        }

        // Interleave replica layers so that a table smaller than the total
        // virtual replica count still receives a proportional prefix. Filtering
        // one backend from this sequence leaves the relative order of all other
        // replicas unchanged, which preserves minimal remapping on churn.
        for (std::uint32_t replica = 0; replica < max_weight; ++replica) {
            for (std::size_t backend_index = 0;
                 backend_index < eligible.size();
                 ++backend_index) {
                const Backend& backend = eligible[backend_index];
                if (replica >= backend.weight) {
                    continue;
                }
                const std::uint64_t first =
                    backend_replica_hash(backend.id, replica,
                                         0x243F6A8885A308D3ULL);
                const std::uint64_t second =
                    backend_replica_hash(backend.id, replica,
                                         0x13198A2E03707344ULL);
                const auto offset =
                    static_cast<std::uint32_t>(first % modulus);
                const auto skip = static_cast<std::uint32_t>(
                    second % skip_modulus) + 1U;
                cursors.push_back(ReplicaCursor{
                    static_cast<std::uint32_t>(backend_index),
                    offset,
                    skip,
                    0U,
                });
            }
        }

        std::size_t filled = 0;
        std::size_t cursor_index = 0;
        while (filled < slots.size()) {
            ReplicaCursor& cursor = cursors[cursor_index];
            const std::uint64_t position =
                (static_cast<std::uint64_t>(cursor.offset) +
                 cursor.next * static_cast<std::uint64_t>(cursor.skip)) %
                static_cast<std::uint64_t>(modulus);
            ++cursor.next;

            const auto slot = static_cast<std::size_t>(position);
            if (slots[slot] == kInvalidBackend) {
                slots[slot] = cursor.backend_index;
                ++filled;
            }
            cursor_index = (cursor_index + 1U) % cursors.size();
        }
    }

    backends_ = std::move(eligible);
    slots_ = std::move(slots);
}

const Backend* MaglevTable::lookup(const FlowKey& key) const noexcept {
    if (backends_.empty()) {
        return nullptr;
    }
    const std::size_t slot = lookup_slot(key);
    const std::uint32_t backend_index = slots_[slot];
    if (backend_index == kInvalidBackend) {
        return nullptr;
    }
    return &backends_[static_cast<std::size_t>(backend_index)];
}

std::optional<std::string_view> MaglevTable::lookup_id(
    const FlowKey& key) const noexcept {
    const Backend* backend = lookup(key);
    if (backend == nullptr) {
        return std::nullopt;
    }
    return std::string_view(backend->id);
}

const Backend* MaglevTable::slot_backend(std::size_t slot) const noexcept {
    if (slot >= slots_.size()) {
        return nullptr;
    }
    const std::uint32_t backend_index = slots_[slot];
    if (backend_index == kInvalidBackend) {
        return nullptr;
    }
    return &backends_[static_cast<std::size_t>(backend_index)];
}

std::optional<std::string_view> MaglevTable::slot_id(
    std::size_t slot) const noexcept {
    const Backend* backend = slot_backend(slot);
    if (backend == nullptr) {
        return std::nullopt;
    }
    return std::string_view(backend->id);
}

std::size_t MaglevTable::lookup_slot(const FlowKey& key) const noexcept {
    return flow_key_hash(key) % static_cast<std::size_t>(table_size_);
}

}  // namespace maglev

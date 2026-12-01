#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "maglev/backend.h"
#include "maglev/flow.h"

namespace maglev {

class MaglevTable {
public:
    static constexpr std::uint32_t kDefaultTableSize = 65537U;

    explicit MaglevTable(std::uint32_t table_size = kDefaultTableSize);

    [[nodiscard]] static bool is_prime(std::uint64_t candidate) noexcept;

    // Builds an immutable lookup table from the current backend description.
    // Only Active backends with non-zero weight participate. The operation is
    // strongly exception-safe: a failed build leaves the previous table intact.
    void build(const std::vector<Backend>& backends);

    [[nodiscard]] const Backend* lookup(const FlowKey& key) const noexcept;
    [[nodiscard]] std::optional<std::string_view> lookup_id(
        const FlowKey& key) const noexcept;

    [[nodiscard]] const Backend* slot_backend(
        std::size_t slot) const noexcept;
    [[nodiscard]] std::optional<std::string_view> slot_id(
        std::size_t slot) const noexcept;

    [[nodiscard]] std::uint32_t table_size() const noexcept {
        return table_size_;
    }

    [[nodiscard]] const std::vector<Backend>& backends() const noexcept {
        return backends_;
    }

    [[nodiscard]] std::size_t backend_count() const noexcept {
        return backends_.size();
    }

    [[nodiscard]] bool empty() const noexcept {
        return backends_.empty();
    }

private:
    [[nodiscard]] std::size_t lookup_slot(const FlowKey& key) const noexcept;

    std::uint32_t table_size_;
    std::vector<Backend> backends_;
    std::vector<std::uint32_t> slots_;
};

}  // namespace maglev

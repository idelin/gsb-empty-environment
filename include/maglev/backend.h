#pragma once

#include <cstdint>
#include <string>

namespace maglev {

enum class BackendState : std::uint8_t {
    Active = 0,
    Drain = 1,
    DrainDead = 2,
    Unavailable = DrainDead,
};

struct Backend {
    std::string id;
    std::uint32_t weight{1};
    BackendState state{BackendState::Active};

    [[nodiscard]] bool accepts_new_connections() const noexcept {
        return state == BackendState::Active && weight != 0;
    }

    [[nodiscard]] bool accepts_existing_connections() const noexcept {
        return state != BackendState::DrainDead;
    }
};

}  // namespace maglev

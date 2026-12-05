#pragma once

#include "esp_security/gdma.hpp"
#include "esp_security/pms.hpp"
#include "esp_security/wcl.hpp"

#include <cstddef>

namespace esp_security {

struct SecurityFetchResult {
    bool accepted{false};
    WclResult wcl{};
    PmsResult pms{};

    explicit constexpr operator bool() const noexcept { return accepted; }
};

/**
 * Integration facade for an emulator instruction fetch. PMS execute
 * permission is checked for the fetched page's owning world first. WCL only
 * commits a transition after that permission check succeeds, keeping the
 * combined operation atomic.
 */
class SecurityArbiter {
public:
    explicit SecurityArbiter(World reset_world = World::World0) noexcept;

    [[nodiscard]] PermissionManager &pms() noexcept { return pms_; }
    [[nodiscard]] const PermissionManager &pms() const noexcept { return pms_; }
    [[nodiscard]] WorldController &wcl() noexcept { return wcl_; }
    [[nodiscard]] const WorldController &wcl() const noexcept { return wcl_; }
    [[nodiscard]] GdmaController &gdma() noexcept { return gdma_; }
    [[nodiscard]] const GdmaController &gdma() const noexcept { return gdma_; }

    [[nodiscard]] SecurityFetchResult
    fetch(Address instruction_address, World instruction_world,
          std::size_t instruction_bytes = 4);

private:
    PermissionManager pms_;
    WorldController wcl_;
    GdmaController gdma_;
};

} // namespace esp_security

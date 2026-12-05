#include "esp_security/arbiter.hpp"

namespace esp_security {

SecurityArbiter::SecurityArbiter(World reset_world) noexcept
    : pms_(), wcl_(reset_world), gdma_(pms_) {}

SecurityFetchResult SecurityArbiter::fetch(Address instruction_address,
                                            World instruction_world,
                                            std::size_t instruction_bytes) {
    const PmsResult permission =
        pms_.checkAccess(instruction_world, instruction_address,
                         instruction_bytes, AccessType::Execute);
    if (!permission.accepted) {
        return SecurityFetchResult{false, WclResult{}, permission};
    }

    const WclResult transition =
        wcl_.fetch(instruction_address, instruction_world);
    return SecurityFetchResult{transition.accepted, transition, permission};
}

} // namespace esp_security

#pragma once

#include "felica/frames.hpp"
#include "felica/types.hpp"

#include <cstdint>
#include <vector>

namespace felica {

struct SessionKeys {
    Key sk1{};
    Key sk2{};
};

Status canonicalizeServiceCodes(const std::vector<std::uint16_t>& input,
                                std::vector<std::uint16_t>& output);

Status canonicalizeNodeCodes(const std::vector<std::uint16_t>& input,
                             std::vector<std::uint16_t>& output);

bool serviceIsAuthorized(const std::vector<std::uint16_t>& authorized_services,
                         std::uint16_t service_code) noexcept;

SessionKeys deriveSessionKeys(const Key& master_key,
                              const Idm& idm,
                              const std::vector<std::uint16_t>& canonical_services,
                              const Challenge& m1c,
                              const Challenge& m2c);

}  // namespace felica

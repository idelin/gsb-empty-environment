#pragma once

#include "vboot_verified_boot.hpp"

#include <cstdint>
#include <vector>

namespace vboot::internal {

bool compute_sha512(ByteView data, std::vector<uint8_t> &digest);
bool constant_time_equal(ByteView lhs, ByteView rhs);

} // namespace vboot::internal

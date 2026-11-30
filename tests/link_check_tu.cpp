// Second translation unit including every header to verify ODR safety of
// the inline library interface across separate compilation units.

#include "pku_audit/pku_audit.hpp"

#include <cstdint>
#include <vector>

namespace pku_audit_link_check {

std::uint32_t buildDenyMask() {
    pku_audit::PkruRegister pkru;
    pkru.denyKey(3U);
    pkru.denyKey(7U);
    return pkru.raw();
}

std::size_t countMatches(const std::vector<std::uint8_t>& code) {
    return pku_audit::scanExecutableBytes(code.data(), code.size())
        .size();
}

const char* version() { return pku_audit::libraryVersion(); }

}  // namespace pku_audit_link_check

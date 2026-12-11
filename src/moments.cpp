// Translation unit for the header-only gsb::MomentStream implementation.
#include "gsb/moments.hpp"

namespace gsb {

int libraryVersion() noexcept {
    return kVersionMajor * 10000 + kVersionMinor * 100 + kVersionPatch;
}

} // namespace gsb

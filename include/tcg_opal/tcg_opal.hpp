#pragma once

// TCG Opal 2.0 embeddable protocol/security library.
//
// Public entry points:
//   - tcg::opal::Token / parseTokenStream      TCG data-stream token codec
//   - tcg::opal::parseComPacket / builders      ComPacket/Packet/SubPacket framing
//   - tcg::opal::RangeTable                    Locking Range overlap/mutex engine
//   - tcg::opal::SessionManager                session + sequence state machine
//   - tcg::opal::MbrShadowArea                MBR shadow integrity manifest
//   - tcg::opal::ControlPlane                  firmware control-plane facade
//
// All headers are C++17 and depend only on the standard library.

#include "tcg_opal/command.hpp"
#include "tcg_opal/control_plane.hpp"
#include "tcg_opal/mbr_shadow.hpp"
#include "tcg_opal/packet.hpp"
#include "tcg_opal/ranges.hpp"
#include "tcg_opal/session.hpp"
#include "tcg_opal/sha256.hpp"
#include "tcg_opal/token.hpp"
#include "tcg_opal/types.hpp"
#include "tcg_opal/uid.hpp"

#define TCG_OPAL_VERSION_MAJOR 1
#define TCG_OPAL_VERSION_MINOR 0
#define TCG_OPAL_VERSION_PATCH 0

namespace tcg::opal {

constexpr const char* libraryVersion() {
    return "1.0.0";
}

} // namespace tcg::opal

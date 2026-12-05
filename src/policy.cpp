#include "nsh_guard/policy.hpp"

#include <algorithm>
#include <ctime>
#include <string>

namespace nshguard {

void KeyRegistry::addKey(KeyRecord record) {
    keys_[record.key_id] = std::move(record);
}

const KeyRecord* KeyRegistry::findKey(std::uint16_t key_id) const {
    const auto iterator = keys_.find(key_id);
    return iterator == keys_.end() ? nullptr : &iterator->second;
}

Status KeyRegistry::authorizeKey(std::uint16_t key_id, std::uint32_t spi,
                                  std::int64_t now_unix) const {
    const KeyRecord* record = findKey(key_id);
    if (record == nullptr) {
        return Status::failure(ErrorCode::UnknownKeyId, "MAC Key Identifier is not configured");
    }
    if (now_unix < record->valid_from_unix || now_unix > record->valid_until_unix) {
        return Status::failure(ErrorCode::KeyTimeWindowViolation,
                               "Key is outside its configured lifetime window");
    }
    const auto allowed = std::find(record->allowed_spis.begin(), record->allowed_spis.end(), spi);
    if (allowed == record->allowed_spis.end()) {
        return Status::failure(ErrorCode::KeySpiScopeViolation,
                               "Key Identifier is not bound to the packet SPI");
    }
    return Status::success();
}

void PathTable::addRoute(PathRoute route) {
    routes_[route.spi] = std::move(route);
}

const PathRoute* PathTable::findRoute(std::uint32_t spi) const {
    const auto iterator = routes_.find(spi);
    return iterator == routes_.end() ? nullptr : &iterator->second;
}

Status PathTable::validateHop(const NshPacket& packet) const {
    const PathRoute* route = findRoute(packet.spi);
    if (route == nullptr) {
        return Status::failure(ErrorCode::UnknownSpi, "SPI is not in the configured tenant path whitelist");
    }
    if (packet.ttl == 0) {
        return Status::failure(ErrorCode::TtlExpired, "NSH TTL is zero on receive");
    }
    if (packet.si > route->entry_si) {
        return Status::failure(ErrorCode::SiIncreased,
                               "Service Index increased above the configured path entry value");
    }
    if (packet.si < route->minimum_si) {
        return Status::failure(ErrorCode::SiOutOfRange, "Service Index is below the legal path interval");
    }
    if (route->require_exact_si && packet.si != route->expected_si) {
        return Status::failure(ErrorCode::SiNotExpected,
                               "Service Index does not match the expected chain step");
    }
    return Status::success();
}

Status checkOamIsolation(const NshPacket& packet) {
    if (!packet.oam || packet.payload.empty()) {
        return Status::success();
    }

    const bool ordinary_data_protocol =
        packet.next_protocol == static_cast<std::uint8_t>(NextProtocol::Ipv4) ||
        packet.next_protocol == static_cast<std::uint8_t>(NextProtocol::Ipv6) ||
        packet.next_protocol == static_cast<std::uint8_t>(NextProtocol::Ethernet) ||
        packet.next_protocol == static_cast<std::uint8_t>(NextProtocol::Mpls);
    const std::uint8_t first_nibble = static_cast<std::uint8_t>(packet.payload[0] >> 4);
    const bool looks_like_ip = first_nibble == 4U || first_nibble == 6U;

    if (ordinary_data_protocol || looks_like_ip) {
        return Status::failure(ErrorCode::OamUserData,
                               "O=1 OAM frame carries ordinary user-data payload");
    }

    const bool recognized_oam_protocol =
        packet.next_protocol == static_cast<std::uint8_t>(NextProtocol::Ioam) ||
        packet.next_protocol == static_cast<std::uint8_t>(NextProtocol::SfcActiveOam);
    if (recognized_oam_protocol) {
        return Status::success();
    }

    return Status::failure(ErrorCode::OamUserData,
                            "O=1 frame carries a non-OAM payload protocol");
}

Status ForwardingGuard::inspectFrame(const Bytes& frame, std::int64_t now_unix,
                                     InspectionReport* report) const {
    if (now_unix == 0) {
        now_unix = static_cast<std::int64_t>(std::time(nullptr));
    }

    ParseResult parsed = parseFrame(frame);
    if (!parsed.status.ok()) return parsed.status;
    const NshPacket& packet = parsed.packet;

    Status path_status = paths_.validateHop(packet);
    if (!path_status.ok()) return path_status;

    const PathRoute* route = paths_.findRoute(packet.spi);
    if (report != nullptr) report->route = route;

    Status oam_status = checkOamIsolation(packet);
    if (!oam_status.ok()) return oam_status;

    MacLocation location;
    MacInfo mac;
    Status mac_location_status = locateMacTlv(frame, packet, location, &mac);
    const bool mac_present = mac_location_status.code != ErrorCode::MissingMacTlv;
    if (report != nullptr) report->mac_present = mac_present;

    if (packet.md_type == static_cast<std::uint8_t>(MdType::FixedLength16) &&
        route != nullptr && route->required_mac_mode > 0) {
        return Status::failure(ErrorCode::MdTypeOneBypass,
                               "MD Type 1 cannot carry RFC 9145 TLV integrity protection");
    }

    if (route != nullptr && route->required_mac_mode > 0) {
        if (!mac_present) {
            return Status::failure(ErrorCode::MissingMacTlv,
                                   "Protected SPI policy requires an RFC 9145 MAC TLV");
        }
        if (!mac_location_status.ok()) return mac_location_status;
        if (static_cast<int>(mac.mode) < route->required_mac_mode) {
            return Status::failure(ErrorCode::MacModeDowngrade,
                                   "MAC Mode is below the SPI policy requirement");
        }
    } else if (mac_present && !mac_location_status.ok()) {
        return mac_location_status;
    }

    if (!mac_present) {
        if (report != nullptr) report->mac_verified = false;
        return Status::success();
    }

    Status key_status = keys_.authorizeKey(mac.key_id, packet.spi, now_unix);
    if (!key_status.ok()) return key_status;

    const KeyRecord* key = keys_.findKey(mac.key_id);
    if (report != nullptr) report->key = key;

    if (route->tenant_id != 0 && key->tenant_id != 0 &&
        route->tenant_id != key->tenant_id) {
        return Status::failure(ErrorCode::KeySpiScopeViolation,
                               "Key tenant scope does not match SPI route tenant");
    }

    Status verify_status = verifyMac(frame, key->secret, mac);
    if (!verify_status.ok()) return verify_status;

    if (report != nullptr) {
        report->mac = std::move(mac);
        report->mac_verified = true;
    }
    return Status::success();
}

}  // namespace nshguard

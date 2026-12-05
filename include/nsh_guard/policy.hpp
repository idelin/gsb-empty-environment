#pragma once

#include "nsh_guard/common.hpp"
#include "nsh_guard/nsh.hpp"
#include "nsh_guard/rfc9145.hpp"
#include "nsh_guard/status.hpp"

#include <cstdint>
#include <map>
#include <vector>

namespace nshguard {

struct KeyRecord {
    std::uint16_t key_id = 0;
    Bytes secret;
    std::uint32_t tenant_id = 0;
    std::vector<std::uint32_t> allowed_spis;
    std::int64_t valid_from_unix = 0;
    std::int64_t valid_until_unix = 0x7FFFFFFFFFFFFFFFLL;
};

class KeyRegistry {
public:
    void addKey(KeyRecord record);
    const KeyRecord* findKey(std::uint16_t key_id) const;
    Status authorizeKey(std::uint16_t key_id, std::uint32_t spi, std::int64_t now_unix) const;

private:
    std::map<std::uint16_t, KeyRecord> keys_;
};

struct PathRoute {
    std::uint32_t spi = 0;
    std::uint32_t tenant_id = 0;
    std::uint8_t minimum_si = 0;
    std::uint8_t entry_si = 255;
    std::uint8_t expected_si = 255;
    bool require_exact_si = true;
    int required_mac_mode = 2;
};

class PathTable {
public:
    void addRoute(PathRoute route);
    const PathRoute* findRoute(std::uint32_t spi) const;
    Status validateHop(const NshPacket& packet) const;

private:
    std::map<std::uint32_t, PathRoute> routes_;
};

struct InspectionReport {
    const PathRoute* route = nullptr;
    const KeyRecord* key = nullptr;
    MacInfo mac;
    bool mac_present = false;
    bool mac_verified = false;
};

Status checkOamIsolation(const NshPacket& packet);

class ForwardingGuard {
public:
    void addKey(KeyRecord record) { keys_.addKey(std::move(record)); }
    void addRoute(PathRoute route) { paths_.addRoute(std::move(route)); }

    const KeyRegistry& keys() const { return keys_; }
    const PathTable& paths() const { return paths_; }

    Status inspectFrame(const Bytes& frame, std::int64_t now_unix = 0,
                        InspectionReport* report = nullptr) const;

private:
    KeyRegistry keys_;
    PathTable paths_;
};

}  // namespace nshguard

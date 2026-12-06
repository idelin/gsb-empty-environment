#pragma once

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

#include "shim6/address.hpp"
#include "shim6/codec.hpp"
#include "shim6/error.hpp"

namespace shim6 {

enum class ContextPhase : std::uint8_t {
    Idle = 0,
    InitiatorWaitingR1,
    InitiatorWaitingR2,
    Established,
    Closed
};

struct Context {
    ContextPhase phase = ContextPhase::Established;
    Ipv6Address local_ulid;
    Ipv6Address peer_ulid;

    std::uint64_t local_tag = 0;
    std::uint64_t peer_tag = 0;

    std::uint32_t initiator_nonce = 0;
    std::uint32_t responder_nonce = 0;

    LocatorListOption local_locators;
    LocatorListOption peer_locators;

    std::uint64_t established_at = 0;
    std::uint64_t last_activity = 0;
};

using LocatorOwnershipCallback =
    std::function<Status(const Ipv6Address& claimed_ulid, const LocatorListOption& locators)>;

LocatorOwnershipCallback allowPrefixes(std::initializer_list<std::string_view> prefixes);
LocatorOwnershipCallback allowExactAddresses(std::vector<Ipv6Address> allowed);

class ContextTable {
public:
    explicit ContextTable(std::size_t capacity = 1024);

    Status insert(const Context& context);
    Context* findByLocalTag(std::uint64_t local_tag);
    const Context* findByLocalTag(std::uint64_t local_tag) const;
    Context* findByUlidPair(const Ipv6Address& local_ulid, const Ipv6Address& peer_ulid);

    bool erase(std::uint64_t local_tag);
    std::size_t size() const { return contexts_.size(); }
    std::size_t capacity() const { return capacity_; }
    const std::map<std::uint64_t, Context>& all() const { return contexts_; }

private:
    std::size_t capacity_;
    std::map<std::uint64_t, Context> contexts_;
};

bool addressInLocatorList(const Ipv6Address& address, const LocatorListOption& list);

} // namespace shim6

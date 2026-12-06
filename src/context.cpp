#include "shim6/context.hpp"

namespace shim6 {

namespace {

bool prefixMatches(const Ipv6Address& address, const Ipv6Address& prefix,
                   std::uint8_t prefix_length) {
    std::size_t full_bytes = prefix_length / 8;
    unsigned int remaining_bits = prefix_length % 8;
    for (std::size_t i = 0; i < full_bytes; ++i) {
        if (address.bytes[i] != prefix.bytes[i]) return false;
    }
    if (remaining_bits != 0 && full_bytes < 16) {
        std::uint8_t mask = static_cast<std::uint8_t>(0xffU << (8 - remaining_bits));
        if ((address.bytes[full_bytes] & mask) != (prefix.bytes[full_bytes] & mask)) {
            return false;
        }
    }
    return true;
}

} // namespace

LocatorOwnershipCallback allowPrefixes(std::initializer_list<std::string_view> prefixes) {
    std::vector<std::pair<Ipv6Address, std::uint8_t>> rules;
    for (std::string_view rule_text : prefixes) {
        std::string_view address_text = rule_text;
        std::uint8_t prefix_length = 128;
        std::size_t slash = rule_text.find('/');
        if (slash != std::string_view::npos) {
            address_text = rule_text.substr(0, slash);
            std::string length_text{rule_text.substr(slash + 1)};
            int parsed = 0;
            for (char character : length_text) {
                if (character < '0' || character > '9') return {};
                parsed = parsed * 10 + (character - '0');
            }
            if (parsed < 0 || parsed > 128) return {};
            prefix_length = static_cast<std::uint8_t>(parsed);
        }
        auto address = Ipv6Address::parse(address_text);
        if (!address.has_value()) return {};
        rules.emplace_back(*address, prefix_length);
    }
    return [rules](const Ipv6Address&, const LocatorListOption& locators) -> Status {
        if (locators.locators.empty()) {
            return Status::failure(ProtocolError::InvalidLocatorList, "empty Locator List");
        }
        for (const Ipv6Address& locator : locators.locators) {
            bool allowed = false;
            for (const auto& rule : rules) {
                if (prefixMatches(locator, rule.first, rule.second)) {
                    allowed = true;
                    break;
                }
            }
            if (!allowed) {
                return Status::failure(ProtocolError::UnauthorizedLocator,
                                        "locator is outside authorized prefixes");
            }
        }
        return Status::success();
    };
}

LocatorOwnershipCallback allowExactAddresses(std::vector<Ipv6Address> allowed) {
    return [allowed = std::move(allowed)](const Ipv6Address&,
                                         const LocatorListOption& locators) -> Status {
        for (const Ipv6Address& locator : locators.locators) {
            if (std::find(allowed.begin(), allowed.end(), locator) == allowed.end()) {
                return Status::failure(ProtocolError::UnauthorizedLocator,
                                        "locator is not in the injected allow-list");
            }
        }
        return Status::success();
    };
}

ContextTable::ContextTable(std::size_t capacity) : capacity_(capacity) {}

Status ContextTable::insert(const Context& context) {
    if (!isValidContextTag(context.local_tag)) {
        return Status::failure(ProtocolError::BadContextTag, "invalid local Context Tag");
    }
    if (contexts_.find(context.local_tag) != contexts_.end()) {
        return Status::failure(ProtocolError::ContextTagCollision,
                               "local Context Tag already exists");
    }
    if (contexts_.size() >= capacity_) {
        return Status::failure(ProtocolError::TableCapacityExceeded,
                               "context table capacity reached");
    }
    contexts_.emplace(context.local_tag, context);
    return Status::success();
}

Context* ContextTable::findByLocalTag(std::uint64_t local_tag) {
    auto it = contexts_.find(local_tag);
    return it == contexts_.end() ? nullptr : &it->second;
}

const Context* ContextTable::findByLocalTag(std::uint64_t local_tag) const {
    auto it = contexts_.find(local_tag);
    return it == contexts_.end() ? nullptr : &it->second;
}

Context* ContextTable::findByUlidPair(const Ipv6Address& local_ulid,
                                      const Ipv6Address& peer_ulid) {
    for (auto& entry : contexts_) {
        const Context& context = entry.second;
        if (context.local_ulid == local_ulid && context.peer_ulid == peer_ulid) {
            return &entry.second;
        }
    }
    return nullptr;
}

bool ContextTable::erase(std::uint64_t local_tag) {
    return contexts_.erase(local_tag) > 0;
}

bool addressInLocatorList(const Ipv6Address& address, const LocatorListOption& list) {
    return std::find(list.locators.begin(), list.locators.end(), address) != list.locators.end();
}

} // namespace shim6

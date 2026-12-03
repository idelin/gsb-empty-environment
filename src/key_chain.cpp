#include "isis/security/key_chain.hpp"

#include <algorithm>
#include <utility>

namespace isis::security {

KeyChain::KeyChain(std::vector<KeyEntry> entries)
    : entries_(std::move(entries))
{
}

void KeyChain::add(KeyEntry entry)
{
    entries_.push_back(std::move(entry));
}

void KeyChain::clear() noexcept
{
    entries_.clear();
}

KeyLookupResult KeyChain::lookup(std::uint16_t key_id,
                                 TimePoint now) const noexcept
{
    const KeyEntry* selected = nullptr;
    bool saw_expired = false;
    bool saw_future = false;

    for (const KeyEntry& entry : entries_) {
        if (entry.key_id != key_id) {
            continue;
        }
        if (now < entry.valid_from) {
            saw_future = true;
            continue;
        }
        if (now >= entry.valid_until) {
            saw_expired = true;
            continue;
        }

        if (selected == nullptr ||
            entry.valid_from > selected->valid_from ||
            (entry.valid_from == selected->valid_from &&
             entry.valid_until > selected->valid_until)) {
            selected = &entry;
        }
    }

    if (selected != nullptr) {
        return {selected, KeyLookupStatus::Found};
    }
    if (saw_expired) {
        return {nullptr, KeyLookupStatus::Expired};
    }
    if (saw_future) {
        return {nullptr, KeyLookupStatus::NotYetValid};
    }
    return {nullptr, KeyLookupStatus::Unknown};
}

const KeyEntry* KeyChain::newest_active(TimePoint now) const noexcept
{
    const KeyEntry* selected = nullptr;
    for (const KeyEntry& entry : entries_) {
        if (now < entry.valid_from || now >= entry.valid_until) {
            continue;
        }
        if (selected == nullptr ||
            entry.valid_from > selected->valid_from ||
            (entry.valid_from == selected->valid_from &&
             entry.valid_until > selected->valid_until)) {
            selected = &entry;
        }
    }
    return selected;
}

const std::vector<KeyEntry>& KeyChain::entries() const noexcept
{
    return entries_;
}

std::size_t KeyChain::size() const noexcept
{
    return entries_.size();
}

} // namespace isis::security

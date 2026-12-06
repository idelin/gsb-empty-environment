#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace ripauth {

struct KeyRecord {
    uint8_t key_id = 0;
    std::vector<uint8_t> secret;
    int64_t accept_start_seconds = 0;
    int64_t accept_end_seconds = std::numeric_limits<int64_t>::max();
    std::string description;

    bool acceptable_at(int64_t now_seconds) const {
        return accept_start_seconds <= now_seconds && now_seconds <= accept_end_seconds;
    }
};

class KeyRing {
public:
    void add_key(const std::string& interface_name, KeyRecord key);

    const KeyRecord* find(const std::string& interface_name, uint8_t key_id) const;

    bool remove_key(const std::string& interface_name, uint8_t key_id);
    void clear_interface(const std::string& interface_name);
    size_t key_count() const;
    size_t interface_count() const;

private:
    std::map<std::string, std::map<uint8_t, KeyRecord>> keys_by_interface_;
};

}  // namespace ripauth

#pragma once

#include "isa100/protocol.hpp"
#include "isa100/types.hpp"

#include <array>
#include <string>
#include <vector>

namespace isa100 {

// ISA100.11a key hierarchy. The roles are security boundaries: a Join Key
// must never be able to authenticate session/control traffic, and a Master
// Key is only for key management distribution.
enum class KeyRole : std::uint8_t {
    Join = 0,    // JK: join procedure only
    Master = 1,  // MK / Global Key: key distribution and update only
    Session = 2, // SK: DL/TL data and valve control frames
};

const char* key_role_name(KeyRole role);

// Policy mapping from frame service class to the only key role allowed to
// protect it. This is the core of the join-key privilege isolation.
KeyRole required_key_role(FrameClass frame_class);

struct KeyCredential {
    std::array<Byte, kAes128KeyBytes> key{};
    KeyRole role = KeyRole::Session;
    std::uint8_t key_index = 0;
    Bytes key_source; // optional Key Source (4 or 8 octets)
    std::string label;

    static KeyCredential join_key(std::uint8_t index,
                                  const std::array<Byte, kAes128KeyBytes>& key,
                                  std::string label = {});
    static KeyCredential master_key(std::uint8_t index,
                                    const std::array<Byte, kAes128KeyBytes>& key,
                                    std::string label = {});
    static KeyCredential session_key(std::uint8_t index,
                                      const std::array<Byte, kAes128KeyBytes>& key,
                                      std::string label = {});
};

// Role-aware key store. Lookup is strict: role + Key ID must match; there is
// no implicit fallback from a low-privilege key to a higher-privilege role.
class KeyStore {
public:
    void add(KeyCredential credential);
    void clear();
    std::size_t size() const;

    // Exact role-scoped lookup by the wire Key Identifier.
    const KeyCredential* find(KeyRole role, std::uint8_t key_index, ByteSpan key_source) const;

    // Lookup by Key ID alone (any role). Used to detect a credential that
    // exists but whose role is not permitted for the frame class.
    const KeyCredential* find_by_id(std::uint8_t key_index, ByteSpan key_source) const;

private:
    std::vector<KeyCredential> keys_;
};

} // namespace isa100

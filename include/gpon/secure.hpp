#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gponsec {

constexpr size_t AES128_KEY_SIZE = 16;
constexpr size_t AES256_KEY_SIZE = 32;

using Key128 = std::array<uint8_t, AES128_KEY_SIZE>;

// Best-effort, optimizer-resistant zeroization of secret material.
void secureZero(void* pointer, size_t length);
void secureZero(Key128& key);

// Constant-time byte comparison (returns true when equal).
bool constantTimeEqual(const uint8_t* lhs, const uint8_t* rhs, size_t length);
bool constantTimeEqual(const Key128& lhs, const Key128& rhs);

bool isAllZero(const uint8_t* pointer, size_t length);

std::string toHex(const uint8_t* data, size_t length);
std::string toHex(const Key128& key);
std::string toHex(const std::vector<uint8_t>& data);

// Parses exactly `expectedBytes` hex bytes; returns false on any error.
bool parseHexKey(const std::string& hex, Key128& key);
bool parseHexBytes(const std::string& hex, std::vector<uint8_t>& out);

// Owning 128-bit key material. The backing array is zeroized when the key is
// reset, reassigned or destroyed so expired key material never lingers in the
// engine's heap/stack slots.
class SecureKey {
public:
    SecureKey() = default;
    explicit SecureKey(const Key128& bytes);
    SecureKey(const uint8_t* bytes, size_t length);

    SecureKey(const SecureKey&) = default;
    SecureKey& operator=(const SecureKey&) = default;

    ~SecureKey() { zeroize(); }

    void assign(const Key128& bytes);
    void assign(const uint8_t* bytes, size_t length);
    void zeroize();

    bool isZeroized() const { return !valid_ || isAllZero(key_.data(), key_.size()); }
    bool valid() const { return valid_; }

    const Key128& bytes() const { return key_; }
    Key128& mutableBytes() { return key_; }
    const uint8_t* data() const { return key_.data(); }
    size_t size() const { return key_.size(); }

    uint64_t generation() const { return generation_; }
    void setGeneration(uint64_t generation) { generation_ = generation; }

private:
    Key128 key_{};
    uint64_t generation_ = 0;
    bool valid_ = false;
};

} // namespace gponsec

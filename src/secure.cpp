#include "gpon/secure.hpp"

#include <cstdio>
#include <cstring>

namespace gponsec {

void secureZero(void* pointer, size_t length) {
    if (pointer == nullptr || length == 0) {
        return;
    }
    // Volatile stores are observable and cannot be optimized away.
    volatile unsigned char* cursor = static_cast<volatile unsigned char*>(pointer);
    for (size_t i = 0; i < length; ++i) {
        cursor[i] = 0;
    }
    // A compiler barrier so later reads of the secret cannot be reordered
    // before the zeroization becomes visible.
    std::memset(const_cast<void*>(pointer), 0, length);
}

void secureZero(Key128& key) {
    secureZero(key.data(), key.size());
}

bool constantTimeEqual(const uint8_t* lhs, const uint8_t* rhs, size_t length) {
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }
    uint8_t difference = 0;
    for (size_t i = 0; i < length; ++i) {
        difference = static_cast<uint8_t>(difference ^ static_cast<uint8_t>(lhs[i] ^ rhs[i]));
    }
    return difference == 0;
}

bool constantTimeEqual(const Key128& lhs, const Key128& rhs) {
    return constantTimeEqual(lhs.data(), rhs.data(), lhs.size());
}

bool isAllZero(const uint8_t* pointer, size_t length) {
    if (pointer == nullptr) {
        return true;
    }
    uint8_t accumulated = 0;
    for (size_t i = 0; i < length; ++i) {
        accumulated = static_cast<uint8_t>(accumulated | pointer[i]);
    }
    return accumulated == 0;
}

std::string toHex(const uint8_t* data, size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (size_t i = 0; i < length; ++i) {
        result[i * 2] = digits[(data[i] >> 4) & 0x0F];
        result[i * 2 + 1] = digits[data[i] & 0x0F];
    }
    return result;
}

std::string toHex(const Key128& key) {
    return toHex(key.data(), key.size());
}

std::string toHex(const std::vector<uint8_t>& data) {
    return toHex(data.data(), data.size());
}

static int hexNibble(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

bool parseHexBytes(const std::string& hex, std::vector<uint8_t>& out) {
    if (hex.size() % 2 != 0) {
        return false;
    }
    std::vector<uint8_t> parsed;
    parsed.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int high = hexNibble(hex[i]);
        int low = hexNibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        parsed.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    out = std::move(parsed);
    return true;
}

bool parseHexKey(const std::string& hex, Key128& key) {
    std::vector<uint8_t> bytes;
    if (!parseHexBytes(hex, bytes) || bytes.size() != AES128_KEY_SIZE) {
        return false;
    }
    std::copy(bytes.begin(), bytes.end(), key.begin());
    return true;
}

SecureKey::SecureKey(const Key128& bytes) {
    assign(bytes);
}

SecureKey::SecureKey(const uint8_t* bytes, size_t length) {
    assign(bytes, length);
}

void SecureKey::assign(const Key128& bytes) {
    key_ = bytes;
    valid_ = true;
}

void SecureKey::assign(const uint8_t* bytes, size_t length) {
    zeroize();
    if (bytes == nullptr || length != key_.size()) {
        valid_ = false;
        return;
    }
    std::copy(bytes, bytes + length, key_.begin());
    valid_ = true;
}

void SecureKey::zeroize() {
    secureZero(key_.data(), key_.size());
    valid_ = false;
}

} // namespace gponsec

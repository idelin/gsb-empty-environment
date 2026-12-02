#include "zmtp/greeting.hpp"

#include <cstring>

namespace zmtp {

const Byte Greeting::SIGNATURE[Greeting::SIGNATURE_SIZE] = {
    0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};

Bytes Greeting::encode() const {
    Bytes out(SIZE, 0);
    std::memcpy(out.data(), SIGNATURE, SIGNATURE_SIZE);
    out[10] = major;
    out[11] = minor;

    const std::string& mechanismName = mechanism;
    if (mechanismName.size() > MECHANISM_SIZE) {
        // Callers are expected to use valid mechanism names; truncate defensively.
        std::memcpy(out.data() + 12, mechanismName.data(), MECHANISM_SIZE);
    } else if (!mechanismName.empty()) {
        std::memcpy(out.data() + 12, mechanismName.data(), mechanismName.size());
    }

    out[32] = asServer ? 0x01 : 0x00;
    // Bytes 33..63 remain zero (reserved filler).
    return out;
}

bool Greeting::parse(const Byte* data, std::size_t length, Greeting& out,
                    std::string& error) {
    if (data == nullptr || length < SIZE) {
        error = "greeting requires at least 64 bytes";
        return false;
    }

    if (std::memcmp(data, SIGNATURE, SIGNATURE_SIZE) != 0) {
        error = "invalid ZMTP greeting signature";
        return false;
    }

    if (data[10] != MAJOR_VERSION) {
        error = "unsupported ZMTP major version: " + std::to_string(data[10]);
        return false;
    }

    Greeting parsed;
    parsed.major = data[10];
    parsed.minor = data[11];

    std::size_t nameLength = 0;
    while (nameLength < MECHANISM_SIZE && data[12 + nameLength] != 0) {
        ++nameLength;
    }
    parsed.mechanism.assign(reinterpret_cast<const char*>(data + 12), nameLength);
    parsed.asServer = (data[32] != 0);

    out = std::move(parsed);
    return true;
}

void GreetingReader::feed(const Byte* data, std::size_t length) {
    if (ready_ || failed_ || data == nullptr || length == 0) return;
    buffer_.insert(buffer_.end(), data, data + length);
    if (buffer_.size() < Greeting::SIZE) return;

    Greeting parsed;
    std::string error;
    if (!Greeting::parse(buffer_.data(), buffer_.size(), parsed, error)) {
        failed_ = true;
        error_ = std::move(error);
        return;
    }
    greeting_ = std::move(parsed);
    ready_ = true;
}

void GreetingReader::reset() {
    buffer_.clear();
    greeting_ = Greeting{};
    ready_ = false;
    failed_ = false;
    error_.clear();
}

}  // namespace zmtp

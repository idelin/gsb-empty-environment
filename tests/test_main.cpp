#include "test_helpers.hpp"

#include <cctype>
#include <cstdlib>
#include <exception>

namespace ltest {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

int& failureCount() {
    static int failures = 0;
    return failures;
}

int& checkCount() {
    static int checks = 0;
    return checks;
}

Registrar::Registrar(const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
}

int runAll() {
    std::printf("lorawan11 core protection test suite\n");
    std::printf("=====================================\n");
    int passed = 0;
    for (const TestCase& test : registry()) {
        const int beforeFailures = failureCount();
        std::printf("[ RUN  ] %s\n", test.name);
        try {
            test.fn();
        } catch (const std::exception& ex) {
            ++failureCount();
            std::printf("    [EXCEPTION] %s: %s\n", test.name, ex.what());
        } catch (...) {
            ++failureCount();
            std::printf("    [EXCEPTION] %s: unknown\n", test.name);
        }
        if (failureCount() == beforeFailures) {
            ++passed;
            std::printf("[ PASS ] %s\n", test.name);
        } else {
            std::printf("[ FAIL ] %s\n", test.name);
        }
    }
    std::printf("=====================================\n");
    std::printf("%d/%d cases passed, %d checks, %d failures\n", passed,
                static_cast<int>(registry().size()), checkCount(),
                failureCount());
    return failureCount() == 0 ? 0 : 1;
}

std::vector<uint8_t> fromHex(const std::string& text) {
    std::string clean;
    clean.reserve(text.size());
    for (char c : text) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            clean.push_back(static_cast<char>(std::tolower(
                static_cast<unsigned char>(c))));
        }
    }
    std::vector<uint8_t> bytes;
    bytes.reserve(clean.size() / 2);
    for (std::size_t i = 0; i + 1 < clean.size(); i += 2) {
        const int high = std::stoi(clean.substr(i, 1), nullptr, 16);
        const int low = std::stoi(clean.substr(i + 1, 1), nullptr, 16);
        bytes.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return bytes;
}

std::string toHex(const uint8_t* data, std::size_t n) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(kDigits[(data[i] >> 4) & 0x0F]);
        out.push_back(kDigits[data[i] & 0x0F]);
    }
    return out;
}

std::string toHex(const std::vector<uint8_t>& bytes) {
    return toHex(bytes.data(), bytes.size());
}

void appendLe16(std::vector<uint8_t>& out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
}

void appendLe32(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
}

uint8_t makeFCtrl(bool downlink, bool ack, bool adrAckReq, bool adr,
                  uint8_t foptsLen) {
    uint8_t ctrl = static_cast<uint8_t>(foptsLen & 0x0Fu);
    if (ack) ctrl |= 0x10u;
    if (adrAckReq) ctrl |= 0x20u;
    if (adr) ctrl |= 0x40u;
    if (downlink) ctrl |= 0x80u;
    return ctrl;
}

std::vector<uint8_t> buildDataMessage(lorawan11::MType mtype,
                                     uint32_t devAddr, uint8_t fctrl,
                                     uint16_t fcnt16,
                                     const std::vector<uint8_t>& fopts,
                                     const std::vector<uint8_t>& tail) {
    std::vector<uint8_t> message;
    message.reserve(1 + 7 + fopts.size() + tail.size());
    message.push_back(static_cast<uint8_t>(
        (static_cast<uint8_t>(mtype) & 0x07u) << 5));  // Major = 0
    appendLe32(message, devAddr);
    message.push_back(fctrl);
    appendLe16(message, fcnt16);
    message.insert(message.end(), fopts.begin(), fopts.end());
    message.insert(message.end(), tail.begin(), tail.end());
    return message;
}

std::vector<uint8_t> withMic(std::vector<uint8_t> message,
                             const lorawan11::Mic4& mic) {
    message.insert(message.end(), mic.begin(), mic.end());
    return message;
}

lorawan11::Mic4 micFromHex(const std::string& hex) {
    const std::vector<uint8_t> bytes = fromHex(hex);
    lorawan11::Mic4 mic{};
    for (std::size_t i = 0; i < 4 && i < bytes.size(); ++i) {
        mic[i] = bytes[i];
    }
    return mic;
}

lorawan11::Key128 keyFromHex(const std::string& hex) {
    const std::vector<uint8_t> bytes = fromHex(hex);
    lorawan11::Key128 key{};
    for (std::size_t i = 0; i < key.size() && i < bytes.size(); ++i) {
        key[i] = bytes[i];
    }
    return key;
}

lorawan11::Eui64 euiFromHex(const std::string& hex) {
    const std::vector<uint8_t> bytes = fromHex(hex);
    lorawan11::Eui64 eui{};
    for (std::size_t i = 0; i < eui.size() && i < bytes.size(); ++i) {
        eui[i] = bytes[i];
    }
    return eui;
}

}  // namespace ltest

int main() {
    return ltest::runAll();
}

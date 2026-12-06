#pragma once

#include <cstdint>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "s2/s2_session.hpp"

namespace s2_test {

inline int& checkCount() {
    static int count = 0;
    return count;
}

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

inline void reportFailure(const char* file, int line, const std::string& expression) {
    ++failureCount();
    std::cerr << "CHECK FAILED " << file << ':' << line << ' ' << expression << '\n';
}

inline s2::ByteVector fromHex(const std::string& hex) {
    s2::ByteVector result;
    auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
        int high = nibble(hex[index]);
        int low = nibble(hex[index + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<s2::Byte>((high << 4) | low));
    }
    return result;
}

template <std::size_t Size>
inline std::array<s2::Byte, Size> hexArray(const std::string& hex) {
    s2::ByteVector bytes = fromHex(hex);
    std::array<s2::Byte, Size> result{};
    if (bytes.size() == Size) {
        std::copy(bytes.begin(), bytes.end(), result.begin());
    }
    return result;
}

inline s2::Aes128Key testKey(std::uint8_t seed) {
    s2::Aes128Key key{};
    for (std::size_t index = 0; index < key.size(); ++index) {
        key[index] = static_cast<s2::Byte>(static_cast<unsigned>(seed) + index * 7U + 3U);
    }
    return key;
}

inline s2::SpanEntropy testSpan(std::uint8_t seed) {
    s2::SpanEntropy span{};
    for (std::size_t index = 0; index < span.size(); ++index) {
        span[index] = static_cast<s2::Byte>(static_cast<unsigned>(seed) + index * 11U + 0x40U);
    }
    return span;
}

inline s2::MpanInnerState testMpanState(std::uint8_t seed) {
    s2::MpanInnerState state{};
    for (std::size_t index = 0; index < state.size(); ++index) {
        state[index] = static_cast<s2::Byte>(static_cast<unsigned>(seed) + index * 13U + 0x80U);
    }
    return state;
}

inline s2::ByteVector asBytes(const std::string& text) {
    return s2::ByteVector(text.begin(), text.end());
}

inline void installAllKeys(s2::S2Endpoint& endpoint) {
    for (int level = 0; level < 3; ++level) {
        auto security_level = static_cast<s2::SecurityLevel>(level);
        if (endpoint.setKey(security_level, testKey(static_cast<std::uint8_t>(0x10 + level * 0x10))) !=
            s2::S2Status::Ok) {
            reportFailure(__FILE__, __LINE__, "installAllKeys");
        }
    }
}

struct UnicastPair {
    std::unique_ptr<s2::S2Endpoint> sender;
    std::unique_ptr<s2::S2Endpoint> receiver;
    s2::Aes128Key key = testKey(0x21);
    s2::SpanEntropy span = testSpan(0x31);
    std::uint32_t home_id = 0x12345678U;
    std::uint8_t sender_node = 0x01;
    std::uint8_t receiver_node = 0x02;
    s2::SecurityLevel level = s2::SecurityLevel::AccessControl;

    static UnicastPair create(s2::SecurityLevel level = s2::SecurityLevel::AccessControl,
                              s2::SecurityLevel required = s2::SecurityLevel::Unauthenticated) {
        UnicastPair pair;
        pair.level = level;
        s2::S2EndpointConfig sender_config{pair.home_id, pair.sender_node, required, 32};
        s2::S2EndpointConfig receiver_config{pair.home_id, pair.receiver_node, required, 32};
        pair.sender = std::make_unique<s2::S2Endpoint>(sender_config);
        pair.receiver = std::make_unique<s2::S2Endpoint>(receiver_config);
        installAllKeys(*pair.sender);
        installAllKeys(*pair.receiver);
        if (pair.sender->installUnicastSpan(pair.sender_node, pair.receiver_node, pair.span,
                                            level) != s2::S2Status::Ok) {
            reportFailure(__FILE__, __LINE__, "sender installUnicastSpan");
        }
        if (pair.receiver->installUnicastSpan(pair.sender_node, pair.receiver_node, pair.span,
                                               level) != s2::S2Status::Ok) {
            reportFailure(__FILE__, __LINE__, "receiver installUnicastSpan");
        }
        return pair;
    }
};

struct MulticastPair {
    std::unique_ptr<s2::S2Endpoint> owner;
    std::unique_ptr<s2::S2Endpoint> member;
    s2::MpanInnerState mpan = testMpanState(0x41);
    std::uint32_t home_id = 0x87654321U;
    std::uint8_t owner_node = 0x01;
    std::uint8_t group = 0x07;
    s2::SecurityLevel level = s2::SecurityLevel::AccessControl;

    static MulticastPair create(s2::SecurityLevel level = s2::SecurityLevel::AccessControl) {
        MulticastPair pair;
        pair.level = level;
        s2::S2EndpointConfig owner_config{pair.home_id, pair.owner_node,
                                           s2::SecurityLevel::Unauthenticated, 32};
        s2::S2EndpointConfig member_config{pair.home_id, 0x02,
                                           s2::SecurityLevel::Unauthenticated, 32};
        pair.owner = std::make_unique<s2::S2Endpoint>(owner_config);
        pair.member = std::make_unique<s2::S2Endpoint>(member_config);
        installAllKeys(*pair.owner);
        installAllKeys(*pair.member);
        if (pair.owner->installMpan(pair.owner_node, pair.group, pair.mpan, level) !=
            s2::S2Status::Ok) {
            reportFailure(__FILE__, __LINE__, "owner installMpan");
        }
        if (pair.member->installMpan(pair.owner_node, pair.group, pair.mpan, level) !=
            s2::S2Status::Ok) {
            reportFailure(__FILE__, __LINE__, "member installMpan");
        }
        return pair;
    }
};

inline s2::ByteVector flipLastCiphertextByte(s2::ByteVector wire) {
    if (wire.size() < s2::kCcmTagSize + 1) {
        return wire;
    }
    wire[wire.size() - s2::kCcmTagSize - 1] =
        static_cast<s2::Byte>(wire[wire.size() - s2::kCcmTagSize - 1] ^ 0x01U);
    return wire;
}

}  // namespace s2_test

#define S2_CHECK(condition)                                                                          \
    do {                                                                                             \
        ++s2_test::checkCount();                                                                     \
        if (!(condition)) {                                                                          \
            s2_test::reportFailure(__FILE__, __LINE__, #condition);                                  \
        }                                                                                            \
    } while (0)

#define S2_CHECK_STATUS(actual, expected)                                                           \
    do {                                                                                             \
        s2::S2Status s2_check_status_actual = (actual);                                              \
        ++s2_test::checkCount();                                                                     \
        if (s2_check_status_actual != (expected)) {                                                  \
            std::cerr << "STATUS CHECK FAILED " << __FILE__ << ':' << __LINE__ << " expected "      \
                      << s2::toString(expected) << " but got "                                      \
                      << s2::toString(s2_check_status_actual) << '\n';                              \
            ++s2_test::failureCount();                                                                \
        }                                                                                            \
    } while (0)

#define S2_CHECK_EQUAL(actual, expected)                                                            \
    do {                                                                                             \
        auto s2_check_actual = (actual);                                                             \
        auto s2_check_expected = (expected);                                                        \
        ++s2_test::checkCount();                                                                     \
        if (!(s2_check_actual == s2_check_expected)) {                                              \
            std::cerr << "EQUALITY CHECK FAILED " << __FILE__ << ':' << __LINE__ << '\n';           \
            ++s2_test::failureCount();                                                                \
        }                                                                                            \
    } while (0)

#define S2_CHECK_EQ(actual, expected) S2_CHECK_EQUAL(actual, expected)

#define S2_RUN_TEST(function)                                                                        \
    do {                                                                                             \
        std::cout << "[ RUN      ] " #function << '\n';                                              \
        function();                                                                                  \
        std::cout << "[       OK ] " #function << '\n';                                              \
    } while (0)

#define S2_TEST_MAIN()                                                                               \
    int main() {                                                                                      \
        S2_RUN_TEST(test_aes128_known_answer);                                                      \
        S2_RUN_TEST(test_aes_ecb_blocks);                                                            \
        S2_RUN_TEST(test_ccm_rfc3610_vector);                                                       \
        S2_RUN_TEST(test_ccm_tamper_and_aad);                                                      \
        S2_RUN_TEST(test_ctr_drbg_known_output_and_rollback);                                       \
        std::cout << "checks=" << s2_test::checkCount()                                              \
                  << " failures=" << s2_test::failureCount() << '\n';                               \
        return s2_test::failureCount() == 0 ? 0 : 1;                                                \
    }

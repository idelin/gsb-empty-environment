#pragma once

#include "zmtp/types.hpp"

#include <cstdio>
#include <sstream>
#include <string>

namespace zt {

inline int& failureCount() {
    static int count = 0;
    return count;
}

inline int& checkCount() {
    static int count = 0;
    return count;
}

inline void reportFailure(const char* file, int line, const std::string& message) {
    ++failureCount();
    std::fprintf(stderr, "[FAIL] %s:%d: %s\n", file, line, message.c_str());
}

inline std::string hex(const zmtp::Bytes& bytes) {
    std::ostringstream out;
    char buffer[4];
    for (unsigned char value : bytes) {
        std::snprintf(buffer, sizeof(buffer), "%02x", value);
        out << buffer;
    }
    return out.str();
}

inline std::string describeMessage(const zmtp::Message& message) {
    std::ostringstream out;
    out << "Message{" << message.size() << " parts: ";
    for (std::size_t i = 0; i < message.size(); ++i) {
        if (i) out << " | ";
        out << "[" << message[i].size() << "B:" << hex(message[i]) << "]";
    }
    out << "}";
    return out.str();
}

}  // namespace zt

#define ZT_CHECK(condition)                                                                \
    do {                                                                                   \
        ++zt::checkCount();                                                                \
        if (!(condition)) {                                                                \
            zt::reportFailure(__FILE__, __LINE__,                                          \
                              std::string("CHECK failed: ") + #condition);                  \
        }                                                                                  \
    } while (0)

#define ZT_CHECK_EQ(actual, expected)                                                      \
    do {                                                                                   \
        ++zt::checkCount();                                                                \
        if (!((actual) == (expected))) {                                                   \
            zt::reportFailure(__FILE__, __LINE__,                                          \
                              std::string("CHECK_EQ failed: ") + #actual + " != " +         \
                                  #expected);                                               \
        }                                                                                  \
    } while (0)

#define ZT_CHECK_BYTES_EQ(actual, expected)                                                \
    do {                                                                                   \
        const zmtp::Bytes& ztActualBytes = (actual);                                       \
        const zmtp::Bytes& ztExpectedBytes = (expected);                                    \
        ++zt::checkCount();                                                                \
        if (ztActualBytes != ztExpectedBytes) {                                            \
            std::ostringstream ztStream;                                                   \
            ztStream << "CHECK_BYTES_EQ failed: " << #actual << "="                        \
                     << zt::hex(ztActualBytes) << " != " << #expected << "="                \
                     << zt::hex(ztExpectedBytes);                                          \
            zt::reportFailure(__FILE__, __LINE__, ztStream.str());                         \
        }                                                                                  \
    } while (0)

#define ZT_TEST_MAIN()                                                                     \
    int main() {                                                                           \
        int result = zt::failureCount() == 0 ? 0 : 1;                                     \
        std::printf("Ran %d checks, %d failures -> %s\n", zt::checkCount(),               \
                    zt::failureCount(), result == 0 ? "PASS" : "FAIL");                    \
        return result;                                                                     \
    }

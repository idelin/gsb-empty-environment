// Optional monotonic timestamp helper. The core library takes timestamps
// explicitly (hardware timer / RTOS tick), so this header is only a
// convenience for POSIX-like hosts, tests and examples.

#pragma once

#include <cstdint>

#if defined(__APPLE__) || defined(__linux__) || defined(__unix__)
#include <time.h>

namespace afdx_guard {

inline int64_t monotonicNowNs() {
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL +
           static_cast<int64_t>(ts.tv_nsec);
}

} // namespace afdx_guard

#else

namespace afdx_guard {

// Portable fallback for toolchains without clock_gettime: integrate with the
// platform monotonic counter and pass the value to Frame::timestamp_ns.
inline int64_t monotonicNowNs() { return 0; }

} // namespace afdx_guard

#endif

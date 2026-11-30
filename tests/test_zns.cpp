// SPDX-License-Identifier: MIT
//
// Unit tests for the ZNS controller model. Self-contained: no external
// test framework is required.

#include "zns/zns.hpp"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void reportFailure(const char* expr, const char* file, int line,
                   const std::string& detail) {
    ++g_failures;
    std::fprintf(stderr, "FAIL %s:%d: %s%s\n", file, line, expr,
                 detail.empty() ? "" : (" | " + detail).c_str());
}

#define EXPECT_TRUE(condition)                                      \
    do {                                                            \
        ++g_checks;                                                 \
        if (!(condition)) {                                         \
            reportFailure(#condition, __FILE__, __LINE__, "");     \
        }                                                           \
    } while (0)

#define EXPECT_EQ(actual, expected)                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        auto actual_value = (actual);                                        \
        auto expected_value = (expected);                                    \
        if (!(actual_value == expected_value)) {                             \
            reportFailure(#actual " == " #expected, __FILE__, __LINE__,     \
                          std::to_string(static_cast<long long>(            \
                              actual_value)));                              \
        }                                                                    \
    } while (0)

using zns::ControllerConfig;
using zns::ZoneConfig;
using zns::ZoneInfo;
using zns::ZnsController;
using zns::ZnsStatus;
using zns::ZoneState;

void buildController(ZnsController& controller,
                     std::size_t zones,
                     std::uint64_t zone_size,
                     std::uint64_t capacity) {
    for (std::size_t i = 0; i < zones; ++i) {
        ZoneConfig zc;
        zc.start_lba = static_cast<std::uint64_t>(i) * zone_size;
        zc.zone_size = zone_size;
        zc.capacity = capacity;
        EXPECT_EQ(controller.addZone(zc), ZnsStatus::kSuccess);
    }
}

ZoneInfo infoOf(ZnsController& controller, std::uint64_t slba) {
    ZoneInfo info;
    EXPECT_TRUE(controller.getZoneInfo(slba, info));
    return info;
}

void testStateMachineAndZcap() {
    ZnsController controller(ControllerConfig{});
    buildController(controller, 2, 8, 5);

    ZoneInfo z0 = infoOf(controller, 0);
    EXPECT_EQ(z0.state, ZoneState::kEmpty);
    EXPECT_EQ(z0.write_pointer, 0U);
    EXPECT_EQ(z0.zone_size, 8U);
    EXPECT_EQ(z0.capacity, 5U);

    // Unaligned sequential write is rejected before any state transition.
    EXPECT_EQ(controller.write(1, 1), ZnsStatus::kUnalignedWrite);
    EXPECT_EQ(infoOf(controller, 0).state, ZoneState::kEmpty);

    // Writing into the ZCAP..ZSZE gap must never be possible.
    EXPECT_EQ(controller.write(0, 6), ZnsStatus::kBoundaryError);
    EXPECT_EQ(infoOf(controller, 0).state, ZoneState::kEmpty);

    // LBAs inside the non-writable tail map to the zone but reject writes.
    EXPECT_EQ(controller.write(5, 1), ZnsStatus::kUnalignedWrite);

    EXPECT_EQ(controller.write(0, 4), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).state,
              ZoneState::kImplicitlyOpened);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 4U);
    EXPECT_EQ(controller.openCount(), 1U);
    EXPECT_EQ(controller.activeCount(), 1U);

    // Final LBA of ZCAP fills the zone and releases both quotas.
    EXPECT_EQ(controller.write(4, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).state, ZoneState::kFull);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 5U);
    EXPECT_EQ(controller.openCount(), 0U);
    EXPECT_EQ(controller.activeCount(), 0U);
    EXPECT_EQ(controller.write(5, 1), ZnsStatus::kZoneIsFull);

    // Explicit open / close transitions plus counter accounting.
    EXPECT_EQ(controller.openZone(8), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 8).state,
              ZoneState::kExplicitlyOpened);
    EXPECT_EQ(controller.openCount(), 1U);
    EXPECT_EQ(controller.activeCount(), 1U);
    EXPECT_EQ(controller.closeZone(8), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 8).state, ZoneState::kClosed);
    EXPECT_EQ(controller.openCount(), 0U);
    EXPECT_EQ(controller.activeCount(), 1U);

    // Reset restores EMPTY and the initial write pointer.
    EXPECT_EQ(controller.resetZone(8), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 8).state, ZoneState::kEmpty);
    EXPECT_EQ(infoOf(controller, 8).write_pointer, 8U);
    EXPECT_EQ(controller.activeCount(), 0U);

    // READ_ONLY / OFFLINE reject writes and cannot be reset.
    EXPECT_EQ(controller.setReadOnly(0), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).state, ZoneState::kReadOnly);
    EXPECT_EQ(controller.write(5, 1), ZnsStatus::kZoneIsReadOnly);
    EXPECT_EQ(controller.resetZone(0), ZnsStatus::kZoneIsReadOnly);
    EXPECT_EQ(controller.setOffline(8), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 8).state, ZoneState::kOffline);
    EXPECT_EQ(controller.write(8, 1), ZnsStatus::kZoneIsOffline);
    EXPECT_EQ(controller.resetZone(8), ZnsStatus::kZoneIsOffline);
}

void testImplicitEvictionAndQuotas() {
    ControllerConfig config;
    config.max_active_resources = 3;  // MAR
    config.max_open_resources = 2;    // MOR
    ZnsController controller(config);
    buildController(controller, 5, 4, 4);

    // Two implicitly opened zones fill MOR.
    EXPECT_EQ(controller.write(0, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.write(4, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.openCount(), 2U);
    EXPECT_EQ(controller.activeCount(), 2U);

    // Third write: MOR full, exactly one implicit victim is auto-closed.
    EXPECT_EQ(controller.write(8, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.openCount(), 2U);
    EXPECT_EQ(controller.activeCount(), 3U);
    EXPECT_EQ(infoOf(controller, 0).state, ZoneState::kClosed);
    EXPECT_EQ(infoOf(controller, 4).state,
              ZoneState::kImplicitlyOpened);
    EXPECT_EQ(infoOf(controller, 8).state,
              ZoneState::kImplicitlyOpened);

    // The victim retains its write pointer and can resume later.
    EXPECT_EQ(controller.write(1, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).state,
              ZoneState::kImplicitlyOpened);
    EXPECT_EQ(infoOf(controller, 4).state, ZoneState::kClosed);

    // MAR is now full (3 active); opening an EMPTY zone fails atomically.
    EXPECT_EQ(controller.write(12, 1),
              ZnsStatus::kTooManyActiveZones);
    EXPECT_EQ(infoOf(controller, 12).state, ZoneState::kEmpty);

    // Closing a zone frees an active slot.
    EXPECT_EQ(controller.closeZone(8), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.activeCount(), 3U);  // CLOSED still active
    EXPECT_EQ(controller.resetZone(8), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.activeCount(), 2U);
    EXPECT_EQ(controller.write(12, 1), ZnsStatus::kSuccess);
}

void testExplicitZoneProtection() {
    ControllerConfig config;
    config.max_open_resources = 2;
    ZnsController controller(config);
    buildController(controller, 5, 4, 4);

    // One explicit and one implicit zone together fill MOR.
    EXPECT_EQ(controller.openZone(0), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.write(4, 1), ZnsStatus::kSuccess);  // implicit
    EXPECT_EQ(controller.openCount(), 2U);

    // With an implicit zone present, MOR pressure evicts only that zone;
    // the explicitly opened zone is never closed by the controller.
    EXPECT_EQ(controller.write(8, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 8).state,
              ZoneState::kImplicitlyOpened);
    EXPECT_EQ(infoOf(controller, 0).state,
              ZoneState::kExplicitlyOpened);
    EXPECT_EQ(infoOf(controller, 4).state, ZoneState::kClosed);

    // Explicit Open likewise evicts an implicit victim, never an explicit
    // one. Zone 8 is the currently implicit zone.
    EXPECT_EQ(controller.openZone(12), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 12).state,
              ZoneState::kExplicitlyOpened);
    EXPECT_EQ(infoOf(controller, 8).state, ZoneState::kClosed);
    EXPECT_EQ(infoOf(controller, 0).state,
              ZoneState::kExplicitlyOpened);

    // Two explicitly opened zones, no implicit victim: new writes and
    // explicit opens must fail with TOO_MANY_OPEN_ZONES.
    EXPECT_EQ(controller.write(8, 1), ZnsStatus::kUnalignedWrite);
    EXPECT_EQ(controller.openZone(8), ZnsStatus::kTooManyOpenZones);
    EXPECT_EQ(infoOf(controller, 8).state, ZoneState::kClosed);

    // An untouched EMPTY zone cannot be implicitly opened either.
    EXPECT_EQ(controller.write(16, 1), ZnsStatus::kTooManyOpenZones);
    EXPECT_EQ(infoOf(controller, 16).state, ZoneState::kEmpty);
    EXPECT_EQ(controller.openZone(16), ZnsStatus::kTooManyOpenZones);
    EXPECT_EQ(infoOf(controller, 16).state, ZoneState::kEmpty);
}

void testZoneAppend() {
    ControllerConfig config;
    config.max_open_resources = 1;
    config.max_zone_append_size_lbas = 4;  // ZASL
    ZnsController controller(config);
    buildController(controller, 2, 8, 6);

    std::uint64_t actual = 0;
    EXPECT_EQ(controller.zoneAppend(0, 4, actual), ZnsStatus::kSuccess);
    EXPECT_EQ(actual, 0U);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 4U);

    // Append over ZASL is rejected without moving the write pointer.
    EXPECT_EQ(controller.zoneAppend(0, 5, actual),
              ZnsStatus::kAppendTooLarge);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 4U);

    // Append crossing ZCAP (only 2 LBAs remain) is rejected.
    EXPECT_EQ(controller.zoneAppend(0, 3, actual),
              ZnsStatus::kBoundaryError);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 4U);

    // Exactly filling ZCAP returns the controller-allocated LBA, goes FULL
    // and frees the single Open slot for another zone.
    EXPECT_EQ(controller.zoneAppend(0, 2, actual), ZnsStatus::kSuccess);
    EXPECT_EQ(actual, 4U);
    EXPECT_EQ(infoOf(controller, 0).state, ZoneState::kFull);
    EXPECT_EQ(controller.openCount(), 0U);
    EXPECT_EQ(controller.activeCount(), 0U);
    EXPECT_EQ(controller.zoneAppend(8, 2, actual), ZnsStatus::kSuccess);
    EXPECT_EQ(actual, 8U);

    // Append must target a zone start LBA; interior LBAs are invalid.
    EXPECT_EQ(controller.zoneAppend(9, 1, actual),
              ZnsStatus::kInvalidLba);
    EXPECT_EQ(controller.zoneAppend(64, 1, actual),
              ZnsStatus::kInvalidLba);
    EXPECT_EQ(controller.zoneAppend(8, 0, actual),
              ZnsStatus::kInvalidSize);

    // MOR eviction also applies to appends.
    EXPECT_EQ(controller.zoneAppend(0, 1, actual),
              ZnsStatus::kZoneIsFull);
}

void testResetAllAndFinish() {
    ControllerConfig config;
    config.max_active_resources = 4;
    ZnsController controller(config);
    buildController(controller, 4, 4, 3);

    EXPECT_EQ(controller.write(0, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.openZone(4), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.write(8, 2), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.write(12, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.setReadOnly(12), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.activeCount(), 3U);  // READ_ONLY drops quotas

    std::uint64_t reset_count = 0;
    EXPECT_EQ(controller.resetAllZones(&reset_count),
              ZnsStatus::kSuccess);
    EXPECT_EQ(reset_count, 3U);
    EXPECT_EQ(infoOf(controller, 0).state, ZoneState::kEmpty);
    EXPECT_EQ(infoOf(controller, 4).state, ZoneState::kEmpty);
    EXPECT_EQ(infoOf(controller, 8).state, ZoneState::kEmpty);
    EXPECT_EQ(infoOf(controller, 12).state, ZoneState::kReadOnly);
    EXPECT_EQ(controller.activeCount(), 0U);

    // Zone Finish fills to ZCAP (not ZSZE) and releases quotas.
    EXPECT_EQ(controller.write(0, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.finishZone(0), ZnsStatus::kSuccess);
    ZoneInfo z0 = infoOf(controller, 0);
    EXPECT_EQ(z0.state, ZoneState::kFull);
    EXPECT_EQ(z0.write_pointer, 3U);
    EXPECT_EQ(controller.activeCount(), 0U);
    EXPECT_EQ(controller.finishZone(0), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.finishZone(12), ZnsStatus::kZoneIsReadOnly);

    // After finish the ZCAP..ZSZE tail remains permanently unwritable.
    EXPECT_EQ(controller.write(3, 1), ZnsStatus::kZoneIsFull);
}

void testZrwa() {
    ZnsController controller(ControllerConfig{});
    buildController(controller, 1, 16, 10);

    // ZRWA on an EMPTY zone implicitly opens it.
    EXPECT_EQ(controller.enableZrwa(0, 6), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).zrwa_active, true);
    EXPECT_EQ(controller.openCount(), 1U);
    EXPECT_EQ(controller.activeCount(), 1U);

    // Random writes inside the window never move the write pointer.
    EXPECT_EQ(controller.writeZrwa(5, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.writeZrwa(1, 3), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 0U);

    // Out-of-window accesses are rejected.
    EXPECT_EQ(controller.writeZrwa(6, 1), ZnsStatus::kZrwaOutOfWindow);
    EXPECT_EQ(controller.writeZrwa(4, 3), ZnsStatus::kZrwaOutOfWindow);

    // Flush advances the write pointer past the highest dirty LBA (5).
    EXPECT_EQ(controller.flushZrwa(0), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 6U);
    EXPECT_EQ(infoOf(controller, 0).state,
              ZoneState::kImplicitlyOpened);

    // A second flush with only low offsets never moves WP backwards.
    EXPECT_EQ(controller.writeZrwa(1, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.flushZrwa(0), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 6U);

    // Closing/finishing a zone with an active ZRWA is rejected.
    EXPECT_EQ(controller.closeZone(0), ZnsStatus::kCloseRejected);
    EXPECT_EQ(controller.finishZone(0), ZnsStatus::kFinishRejected);

    // Sequential writing through the remaining capacity fills the zone,
    // terminates the ZRWA and releases all quotas.
    EXPECT_EQ(controller.write(6, 4), ZnsStatus::kSuccess);  // WP -> 10
    ZoneInfo z0 = infoOf(controller, 0);
    EXPECT_EQ(z0.state, ZoneState::kFull);
    EXPECT_EQ(z0.zrwa_active, false);
    EXPECT_EQ(controller.openCount(), 0U);
    EXPECT_EQ(controller.activeCount(), 0U);
    EXPECT_EQ(controller.flushZrwa(0), ZnsStatus::kZrwaNotEnabled);

    // Writes into the ZCAP..ZSZE tail of a FULL zone are impossible.
    EXPECT_EQ(controller.write(10, 1), ZnsStatus::kZoneIsFull);
}

void testZrwaFlushBoundary() {
    ZnsController controller(ControllerConfig{});
    buildController(controller, 1, 8, 4);

    // Window is allowed to cover exactly the remaining ZCAP.
    EXPECT_EQ(controller.enableZrwa(0, 4), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.writeZrwa(0, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.writeZrwa(3, 1), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.flushZrwa(0), ZnsStatus::kSuccess);

    ZoneInfo z0 = infoOf(controller, 0);
    EXPECT_EQ(z0.write_pointer, 4U);
    EXPECT_EQ(z0.state, ZoneState::kFull);
    EXPECT_EQ(z0.zrwa_active, false);
    EXPECT_EQ(controller.openCount(), 0U);
    EXPECT_EQ(controller.activeCount(), 0U);

    // A window may not extend beyond SLBA + ZCAP.
    EXPECT_EQ(controller.resetZone(0), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.write(0, 2), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.enableZrwa(0, 3),
              ZnsStatus::kZrwaSizeInvalid);
    EXPECT_EQ(controller.enableZrwa(0, 2), ZnsStatus::kSuccess);
    EXPECT_EQ(controller.enableZrwa(0, 1),
              ZnsStatus::kZrwaAlreadyEnabled);

    // An empty flush leaves the write pointer untouched.
    EXPECT_EQ(controller.flushZrwa(0), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).write_pointer, 2U);

    // Reset terminates the ZRWA.
    EXPECT_EQ(controller.resetZone(0), ZnsStatus::kSuccess);
    EXPECT_EQ(infoOf(controller, 0).zrwa_active, false);
    EXPECT_EQ(controller.writeZrwa(0, 1), ZnsStatus::kZrwaNotEnabled);
}

void testInvalidArguments() {
    ZnsController controller(ControllerConfig{});

    ZoneConfig bad_size;
    bad_size.start_lba = 0;
    bad_size.zone_size = 0;
    bad_size.capacity = 0;
    EXPECT_EQ(controller.addZone(bad_size), ZnsStatus::kInvalidArgument);

    ZoneConfig bad_cap;
    bad_cap.start_lba = 0;
    bad_cap.zone_size = 4;
    bad_cap.capacity = 5;
    EXPECT_EQ(controller.addZone(bad_cap), ZnsStatus::kInvalidArgument);

    ZoneConfig first;
    first.start_lba = 0;
    first.zone_size = 4;
    first.capacity = 3;
    EXPECT_EQ(controller.addZone(first), ZnsStatus::kSuccess);

    ZoneConfig gap;
    gap.start_lba = 8;  // expected start is 4
    gap.zone_size = 4;
    gap.capacity = 4;
    EXPECT_EQ(controller.addZone(gap), ZnsStatus::kInvalidArgument);

    EXPECT_EQ(controller.openZone(99), ZnsStatus::kInvalidLba);
    EXPECT_EQ(controller.closeZone(99), ZnsStatus::kInvalidLba);
    EXPECT_EQ(controller.resetZone(99), ZnsStatus::kInvalidLba);
    EXPECT_EQ(controller.finishZone(99), ZnsStatus::kInvalidLba);
    ZoneInfo missing;
    EXPECT_TRUE(!controller.getZoneInfo(99, missing));

    // Close/finish on an EMPTY zone are illegal.
    EXPECT_EQ(controller.closeZone(0), ZnsStatus::kCloseRejected);
}

void testConcurrentAppends() {
    ControllerConfig config;
    config.max_zone_append_size_lbas = 2;
    ZnsController controller(config);
    buildController(controller, 1, 64, 64);

    constexpr int kThreads = 8;
    constexpr int kPerThread = 8;  // 64 LBAs total == ZCAP
    std::vector<std::thread> threads;
    std::atomic<int> failures{0};

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&controller, &failures]() {
            for (int i = 0; i < kPerThread; ++i) {
                std::uint64_t actual = 0;
                if (controller.zoneAppend(0, 1, actual) !=
                    ZnsStatus::kSuccess) {
                    ++failures;
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(failures.load(), 0);
    ZoneInfo z0 = infoOf(controller, 0);
    EXPECT_EQ(z0.write_pointer, 64U);
    EXPECT_EQ(z0.state, ZoneState::kFull);

    // Every capacity LBA has been consumed; further appends fail.
    std::uint64_t actual = 0;
    EXPECT_EQ(controller.zoneAppend(0, 1, actual),
              ZnsStatus::kZoneIsFull);
}

}  // namespace

int main() {
    testStateMachineAndZcap();
    testImplicitEvictionAndQuotas();
    testExplicitZoneProtection();
    testZoneAppend();
    testResetAllAndFinish();
    testZrwa();
    testZrwaFlushBoundary();
    testInvalidArguments();
    testConcurrentAppends();

    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

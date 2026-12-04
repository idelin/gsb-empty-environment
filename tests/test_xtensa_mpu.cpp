#include "xtensa_mpu/xtensa_mpu.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace {

using xtensa_mpu::AccessFault;
using xtensa_mpu::AccessKind;
using xtensa_mpu::BackgroundMap;
using xtensa_mpu::PrivilegeRing;
using xtensa_mpu::RingAccess;
using xtensa_mpu::SegmentDescriptor;
using xtensa_mpu::UpdateError;

int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", file, line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

std::uint8_t rights(RingAccess kernel, RingAccess user) {
    return xtensa_mpu::makeAccessRights(kernel, user);
}

SegmentDescriptor segment(std::uint32_t start, bool valid, std::uint8_t access_rights,
                          std::uint16_t memory_type = 0x002u) {
    SegmentDescriptor descriptor;
    descriptor.start_address = start;
    descriptor.valid = valid;
    descriptor.access_rights = access_rights;
    descriptor.memory_type = memory_type;
    return descriptor;
}

void testDescriptorValidation() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.isBackgroundMapValid());

    auto result = engine.writeSegment(
        0, segment(0x1001u, true, rights(RingAccess::ReadWrite, RingAccess::None)));
    CHECK(result.error == UpdateError::MisalignedAddress);
    CHECK(result.segment_index == 0u);

    result = engine.writeSegment(
        0, segment(0x1000u, true, 0x10u, 0x002u));
    CHECK(result.error == UpdateError::ReservedAccessRights);

    result = engine.writeSegment(
        0, segment(0x1000u, true, rights(RingAccess::Read, RingAccess::None), 0x200u));
    CHECK(result.error == UpdateError::ReservedMemoryType);

    result = engine.writeSegment(
        xtensa_mpu::kForegroundSegmentCount,
        segment(0x2000u, true, rights(RingAccess::Read, RingAccess::None)));
    CHECK(result.error == UpdateError::IndexOutOfRange);

    CHECK(engine.writeSegment(
        0, segment(0x1000u, true, rights(RingAccess::ReadWrite, RingAccess::None),
                   0x1ffu))
              .ok());
    CHECK(engine.segment(0).valid);
    CHECK(engine.segment(0).start_address == 0x1000u);
    CHECK(engine.segment(0).access_rights ==
          rights(RingAccess::ReadWrite, RingAccess::None));
    CHECK(engine.segment(0).memory_type == 0x1ffu);
    CHECK(!engine.segment(0).locked);
}

void testOutOfOrderSegmentStarts() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x2000u, true, rights(RingAccess::Read, RingAccess::None)))
              .ok());

    auto rejected = engine.writeSegment(
        1, segment(0x1000u, true, rights(RingAccess::Read, RingAccess::None)));
    CHECK(rejected.error == UpdateError::NonMonotonicAddress);
    CHECK(rejected.segment_index == 1u);
    CHECK(!engine.segment(1).valid);
    CHECK(engine.segment(1).start_address == 0u);

    CHECK(engine.writeSegment(
        2, segment(0x3000u, true, rights(RingAccess::Read, RingAccess::None)))
              .ok());

    rejected = engine.writeSegment(
        2, segment(0x1000u, true, rights(RingAccess::Read, RingAccess::None)));
    CHECK(rejected.error == UpdateError::NonMonotonicAddress);
    CHECK(engine.segment(2).start_address == 0x3000u);

    xtensa_mpu::MpuEngine insertion_order;
    CHECK(insertion_order
              .writeSegment(0, segment(0x1000u, true,
                                       rights(RingAccess::Read, RingAccess::None)))
              .ok());
    CHECK(insertion_order
              .writeSegment(2, segment(0x3000u, true,
                                       rights(RingAccess::Read, RingAccess::None)))
              .ok());
    CHECK(insertion_order
              .writeSegment(1, segment(0x2000u, true,
                                       rights(RingAccess::Read, RingAccess::None)))
              .ok());

    xtensa_mpu::MpuEngine equal_starts;
    CHECK(equal_starts
              .writeSegment(0, segment(0x1000u, true,
                                       rights(RingAccess::Read, RingAccess::None)))
              .ok());
    CHECK(equal_starts
              .writeSegment(1, segment(0x1000u, true,
                                       rights(RingAccess::Read, RingAccess::None)))
              .ok());
}

void testInvalidEntryOrderingOnEnable() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x2000u, true, rights(RingAccess::Read, RingAccess::None)))
              .ok());

    CHECK(engine.writeSegment(
        1, segment(0x1000u, false, rights(RingAccess::Read, RingAccess::None)))
              .ok());

    auto rejected = engine.writeSegment(
        1, segment(0x1000u, true, rights(RingAccess::Read, RingAccess::None)));
    CHECK(rejected.error == UpdateError::NonMonotonicAddress);
    CHECK(!engine.segment(1).valid);
    CHECK(engine.segment(1).start_address == 0x1000u);
}

void testMonotonicLocks() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x1000u, true,
                   rights(RingAccess::ReadWrite, RingAccess::Read)))
              .ok());
    CHECK(engine.writeSegment(
        1, segment(0x2000u, true,
                   rights(RingAccess::ReadWrite, RingAccess::Read)))
              .ok());

    CHECK(engine.lockSegment(0).ok());
    CHECK(engine.segment(0).locked);

    auto rejected = engine.writeSegment(
        0, segment(0x1000u, true,
                   rights(RingAccess::ReadWrite, RingAccess::ReadWrite)));
    CHECK(rejected.error == UpdateError::LockedEntry);
    CHECK(engine.segment(0).access_rights ==
          rights(RingAccess::ReadWrite, RingAccess::Read));

    rejected = engine.writeSegment(
        1, segment(0x3000u, true,
                   rights(RingAccess::ReadWrite, RingAccess::Read)));
    CHECK(rejected.error == UpdateError::LockedNextStart);
    CHECK(engine.segment(1).start_address == 0x2000u);

    CHECK(engine.writeSegment(
        1, segment(0x2000u, true,
                   rights(RingAccess::ReadWrite, RingAccess::ReadWrite)))
              .ok());
    CHECK(engine.segment(1).access_rights ==
          rights(RingAccess::ReadWrite, RingAccess::ReadWrite));
    CHECK(engine.segment(0).locked);
    CHECK(!engine.segment(1).locked);

    CHECK(engine.lockSegment(0).ok());
    CHECK(engine.segment(0).locked);
}

xtensa_mpu::MpuEngine boundaryEngine() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x1000u, true, rights(RingAccess::Read, RingAccess::Read)))
              .ok());
    CHECK(engine.writeSegment(
        1, segment(0x2000u, true,
                   rights(RingAccess::ReadWrite, RingAccess::ReadWrite)))
              .ok());
    engine.setEnabledMask(0x3u);
    return engine;
}

void testCrossBoundaryReadWrite() {
    auto engine = boundaryEngine();

    const auto crossing_read =
        engine.checkRead(0x1ffcu, 8u, PrivilegeRing::User);
    CHECK(crossing_read.allowed);
    CHECK(crossing_read.crossed_boundary);
    CHECK(crossing_read.span_count == 2u);
    CHECK(crossing_read.spans[0].begin == 0x1ffcu);
    CHECK(crossing_read.spans[0].end == 0x2000u);
    CHECK(crossing_read.spans[0].segment == 0u);
    CHECK(crossing_read.spans[0].allowed);
    CHECK(crossing_read.spans[1].begin == 0x2000u);
    CHECK(crossing_read.spans[1].end == 0x2004u);
    CHECK(crossing_read.spans[1].segment == 1u);
    CHECK(crossing_read.spans[1].allowed);

    const auto crossing_write =
        engine.checkWrite(0x1ffcu, 8u, PrivilegeRing::User);
    CHECK(!crossing_write.allowed);
    CHECK(crossing_write.fault == AccessFault::WriteDenied);
    CHECK(crossing_write.denied_address == 0x1ffcu);
    CHECK(crossing_write.denied_segment == 0u);
    CHECK(crossing_write.denied_span == 0u);
    CHECK(crossing_write.span_count == 2u);
    CHECK(!crossing_write.spans[0].allowed);
    CHECK(crossing_write.spans[1].allowed);

    const auto exact_end =
        engine.checkRead(0x1ffcu, 4u, PrivilegeRing::User);
    CHECK(exact_end.allowed);
    CHECK(!exact_end.crossed_boundary);
    CHECK(exact_end.span_count == 1u);
    CHECK(exact_end.denied_segment ==
          static_cast<std::uint8_t>(xtensa_mpu::kNoSegment));

    const auto start_at_boundary =
        engine.checkRead(0x2000u, 8u, PrivilegeRing::User);
    CHECK(start_at_boundary.allowed);
    CHECK(!start_at_boundary.crossed_boundary);
    CHECK(start_at_boundary.span_count == 1u);
    CHECK(start_at_boundary.spans[0].segment == 1u);
}

void testCrossBoundaryWriteDeniedAtSecondSegment() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x1000u, true,
                   rights(RingAccess::ReadWrite, RingAccess::ReadWrite)))
              .ok());
    CHECK(engine.writeSegment(
        1, segment(0x2000u, true, rights(RingAccess::Read, RingAccess::Read)))
              .ok());
    engine.setEnabledMask(0x3u);

    const auto report = engine.checkWrite(0x1ffcu, 8u, PrivilegeRing::User);
    CHECK(!report.allowed);
    CHECK(report.fault == AccessFault::WriteDenied);
    CHECK(report.denied_address == 0x2000u);
    CHECK(report.denied_segment == 1u);
    CHECK(report.denied_span == 1u);
    CHECK(report.span_count == 2u);
    CHECK(report.spans[0].allowed);
    CHECK(!report.spans[1].allowed);
}

void testCrossBoundaryFetch() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x1000u, true,
                   rights(RingAccess::ReadWriteExecute,
                          RingAccess::ReadWriteExecute)))
              .ok());
    CHECK(engine.writeSegment(
        1, segment(0x2000u, true, rights(RingAccess::Read, RingAccess::Read)))
              .ok());
    engine.setEnabledMask(0x3u);

    const auto crossing_fetch =
        engine.checkFetch(0x1ffcu, 8u, PrivilegeRing::User);
    CHECK(!crossing_fetch.allowed);
    CHECK(crossing_fetch.fault == AccessFault::ExecuteDenied);
    CHECK(crossing_fetch.denied_address == 0x2000u);
    CHECK(crossing_fetch.denied_segment == 1u);
    CHECK(crossing_fetch.crossed_boundary);
    CHECK(crossing_fetch.span_count == 2u);
    CHECK(crossing_fetch.spans[0].allowed);
    CHECK(!crossing_fetch.spans[1].allowed);

    const auto short_fetch =
        engine.checkFetch(0x1ffcu, 4u, PrivilegeRing::User);
    CHECK(short_fetch.allowed);
    CHECK(!short_fetch.crossed_boundary);
    CHECK(short_fetch.span_count == 1u);
}

void testPrivilegeRingIsolation() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x1000u, true,
                   rights(RingAccess::ReadWriteExecute, RingAccess::None)))
              .ok());
    CHECK(engine.writeSegment(
        1, segment(0x2000u, true,
                   rights(RingAccess::None, RingAccess::ReadWrite)))
              .ok());
    engine.setEnabledMask(0x3u);

    CHECK(engine.checkRead(0x1000u, 4u, PrivilegeRing::Kernel).allowed);
    CHECK(engine.checkWrite(0x1000u, 4u, PrivilegeRing::Kernel).allowed);
    CHECK(engine.checkFetch(0x1000u, 4u, PrivilegeRing::Kernel).allowed);

    const auto user_read = engine.checkRead(0x1000u, 4u, PrivilegeRing::User);
    CHECK(!user_read.allowed);
    CHECK(user_read.fault == AccessFault::ReadDenied);
    CHECK(user_read.denied_segment == 0u);

    const auto user_write = engine.checkWrite(0x1000u, 4u, PrivilegeRing::User);
    CHECK(!user_write.allowed);
    CHECK(user_write.fault == AccessFault::WriteDenied);
    CHECK(user_write.denied_segment == 0u);

    const auto user_fetch = engine.checkFetch(0x1000u, 4u, PrivilegeRing::User);
    CHECK(!user_fetch.allowed);
    CHECK(user_fetch.fault == AccessFault::ExecuteDenied);
    CHECK(user_fetch.denied_segment == 0u);

    const auto kernel_read = engine.checkRead(0x2000u, 4u, PrivilegeRing::Kernel);
    CHECK(!kernel_read.allowed);
    CHECK(kernel_read.fault == AccessFault::ReadDenied);
    CHECK(kernel_read.denied_segment == 1u);

    CHECK(engine.checkRead(0x2000u, 4u, PrivilegeRing::User).allowed);
    CHECK(engine.checkWrite(0x2000u, 4u, PrivilegeRing::User).allowed);
    CHECK(!engine.checkFetch(0x2000u, 4u, PrivilegeRing::User).allowed);
}

void testBoundaryWriteCannotLeakPrivilege() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0x1000u, true,
                   rights(RingAccess::None, RingAccess::ReadWrite)))
              .ok());
    CHECK(engine.writeSegment(
        1, segment(0x2000u, true,
                   rights(RingAccess::ReadWriteExecute, RingAccess::None)))
              .ok());
    engine.setEnabledMask(0x3u);

    const auto crossing =
        engine.checkWrite(0x1ffcu, 8u, PrivilegeRing::User);
    CHECK(!crossing.allowed);
    CHECK(crossing.fault == AccessFault::WriteDenied);
    CHECK(crossing.denied_address == 0x2000u);
    CHECK(crossing.denied_segment == 1u);
    CHECK(crossing.spans[0].allowed);
    CHECK(!crossing.spans[1].allowed);
}

void testMpuEnableFallbackAndBackground() {
    xtensa_mpu::MpuEngine engine;
    engine.setEnabledMask(0u);

    const auto user_background =
        engine.checkRead(0x1000u, 4u, PrivilegeRing::User);
    CHECK(!user_background.allowed);
    CHECK(user_background.fault == AccessFault::ReadDenied);
    CHECK(user_background.denied_segment ==
          static_cast<std::uint8_t>(xtensa_mpu::kNoSegment));
    CHECK(user_background.span_count == 1u);
    CHECK(!user_background.spans[0].foreground);

    const auto kernel_background =
        engine.checkRead(0x1000u, 4u, PrivilegeRing::Kernel);
    CHECK(kernel_background.allowed);
    CHECK(!kernel_background.spans[0].foreground);
    CHECK(kernel_background.spans[0].memory_type == 0x002u);

    CHECK(engine.writeSegment(
        0, segment(0x1000u, true, rights(RingAccess::Read, RingAccess::Read)))
              .ok());
    engine.setEnabledMask(0x1u);
    const auto user_foreground =
        engine.checkRead(0x1000u, 4u, PrivilegeRing::User);
    CHECK(user_foreground.allowed);
    CHECK(user_foreground.spans[0].foreground);
    CHECK(user_foreground.spans[0].segment == 0u);

    engine.setEnabledMask(0u);
    const auto disabled_again =
        engine.checkRead(0x1000u, 4u, PrivilegeRing::User);
    CHECK(!disabled_again.allowed);
    CHECK(!disabled_again.spans[0].foreground);
}

void testBackgroundBoundaryAndStaticMap() {
    xtensa_mpu::MpuEngine engine;

    const auto crossing =
        engine.checkRead(0x0ffffffcu, 8u, PrivilegeRing::Kernel);
    CHECK(crossing.allowed);
    CHECK(crossing.crossed_boundary);
    CHECK(crossing.span_count == 2u);
    CHECK(!crossing.spans[0].foreground);
    CHECK(!crossing.spans[1].foreground);
    CHECK(crossing.spans[0].begin == 0x0ffffffcu);
    CHECK(crossing.spans[0].end == 0x10000000u);
    CHECK(crossing.spans[1].begin == 0x10000000u);
    CHECK(crossing.spans[1].end == 0x10000004u);

    const auto invalid_background =
        engine.checkRead(0x0ffffffcu, 8u, PrivilegeRing::User);
    CHECK(!invalid_background.allowed);
    CHECK(invalid_background.fault == AccessFault::ReadDenied);
}

void testAddressOverflowAndTopOfAddressSpace() {
    xtensa_mpu::MpuEngine engine;
    CHECK(engine.writeSegment(
        0, segment(0xffffffe0u, true,
                   rights(RingAccess::Read, RingAccess::Read)))
              .ok());
    engine.setEnabledMask(0x1u);

    const auto top = engine.checkRead(0xfffffffcu, 4u, PrivilegeRing::User);
    CHECK(top.allowed);
    CHECK(top.end_exclusive == xtensa_mpu::kAddressSpaceEnd);
    CHECK(top.span_count == 1u);
    CHECK(top.spans[0].segment == 0u);

    const auto overflow =
        engine.checkWrite(0xfffffffcu, 8u, PrivilegeRing::Kernel);
    CHECK(!overflow.allowed);
    CHECK(overflow.fault == AccessFault::AddressOverflow);

    const auto zero_size =
        engine.checkRead(0x1000u, 0u, PrivilegeRing::Kernel);
    CHECK(!zero_size.allowed);
    CHECK(zero_size.fault == AccessFault::InvalidSize);
}

void testInvalidBackgroundConfiguration() {
    BackgroundMap invalid = xtensa_mpu::kDefaultBackgroundMap;
    invalid[0].end_address = 0x0fffffefu;
    xtensa_mpu::MpuEngine engine(invalid);

    CHECK(!engine.isBackgroundMapValid());
    const auto report = engine.checkRead(0x1000u, 4u, PrivilegeRing::Kernel);
    CHECK(!report.allowed);
    CHECK(report.fault == AccessFault::InvalidBackgroundMap);

    const auto update = engine.writeSegment(
        0, segment(0x1000u, true, rights(RingAccess::Read, RingAccess::None)));
    CHECK(update.error == UpdateError::InvalidBackgroundMap);
}

void testAccessRightsLayout() {
    CHECK(rights(RingAccess::None, RingAccess::None) == 0x0u);
    CHECK(rights(RingAccess::Read, RingAccess::None) == 0x1u);
    CHECK(rights(RingAccess::ReadWrite, RingAccess::None) == 0x2u);
    CHECK(rights(RingAccess::ReadWriteExecute, RingAccess::None) == 0x3u);
    CHECK(rights(RingAccess::None, RingAccess::Read) == 0x4u);
    CHECK(rights(RingAccess::Read, RingAccess::Read) == 0x5u);
    CHECK(rights(RingAccess::ReadWriteExecute, RingAccess::ReadWriteExecute) == 0xfu);
    CHECK(xtensa_mpu::accessModeForRing(0x5u, PrivilegeRing::Kernel) ==
          RingAccess::Read);
    CHECK(xtensa_mpu::accessModeForRing(0x5u, PrivilegeRing::User) ==
          RingAccess::Read);
}

struct TestCase {
    const char* name;
    void (*function)();
};

constexpr TestCase kTests[] = {
    {"descriptor validation", testDescriptorValidation},
    {"out-of-order segment starts", testOutOfOrderSegmentStarts},
    {"invalid entry ordering on enable", testInvalidEntryOrderingOnEnable},
    {"monotonic locks", testMonotonicLocks},
    {"cross-boundary read/write", testCrossBoundaryReadWrite},
    {"cross-boundary write denied at second segment",
     testCrossBoundaryWriteDeniedAtSecondSegment},
    {"cross-boundary fetch", testCrossBoundaryFetch},
    {"privilege ring isolation", testPrivilegeRingIsolation},
    {"boundary write cannot leak privilege", testBoundaryWriteCannotLeakPrivilege},
    {"MPUENB fallback and background", testMpuEnableFallbackAndBackground},
    {"background boundary and static map", testBackgroundBoundaryAndStaticMap},
    {"address overflow and top of address space",
     testAddressOverflowAndTopOfAddressSpace},
    {"invalid background configuration", testInvalidBackgroundConfiguration},
    {"access-rights layout", testAccessRightsLayout},
};

}  // namespace

int main() {
    for (const TestCase& test : kTests) {
        const int before = g_failures;
        test.function();
        if (g_failures == before) {
            std::printf("[PASS] %s\n", test.name);
        } else {
            std::printf("[FAIL] %s\n", test.name);
        }
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all %zu tests passed\n", sizeof(kTests) / sizeof(kTests[0]));
    return 0;
}

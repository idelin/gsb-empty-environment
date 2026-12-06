#include "cbass/firewall.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

void check_reason(cbass::Reason actual, cbass::Reason expected,
                  const std::string& expression, int line) {
    if (actual != expected) {
        std::cerr << "FAIL line " << line << ": " << expression
                  << " (reason mismatch: got "
                  << static_cast<int>(actual) << ", expected "
                  << static_cast<int>(expected) << ")\n";
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)
#define CHECK_REASON(actual, expected) \
    check_reason((actual), (expected), #actual, __LINE__)

constexpr std::uint16_t kAllPermissionBits =
    cbass::PermissionRead | cbass::PermissionWrite |
    cbass::PermissionExecute | cbass::PermissionSecure |
    cbass::PermissionNonsecure | cbass::PermissionPrivileged |
    cbass::PermissionUser | cbass::PermissionDebug |
    cbass::PermissionData;

std::uint16_t required_mask(cbass::AccessRequest request) {
    return cbass::required_permission_mask(request);
}

cbass::PermissionSlot exact_permission(std::uint8_t priv_id,
                                       std::uint16_t mask) {
    return {priv_id, mask};
}

cbass::PermissionSlot wildcard_permission(std::uint16_t mask) {
    return {cbass::kWildcardPrivId, mask};
}

cbass::RegionConfig make_region(std::uint64_t start, std::uint64_t end,
                                bool background,
                                cbass::PermissionSlot slot0,
                                cbass::PermissionSlot slot1 = {},
                                cbass::PermissionSlot slot2 = {}) {
    cbass::RegionConfig region;
    region.control.enable = true;
    region.control.background = background;
    region.control.cacheable = true;
    region.start_address = start;
    region.end_address = end;
    region.permissions[0] = slot0;
    region.permissions[1] = slot1;
    region.permissions[2] = slot2;
    return region;
}

cbass::AccessRequest make_access(std::uint8_t priv_id, std::uint64_t address,
                                 std::uint64_t length,
                                 cbass::AccessOperation operation) {
    cbass::AccessRequest request;
    request.priv_id = priv_id;
    request.is_secure = true;
    request.is_privileged = true;
    request.is_debug = false;
    request.operation = operation;
    request.address = address;
    request.length = length;
    return request;
}

void test_foreground_background_arbitration() {
    cbass::Firewall firewall;

    const auto foreground = make_region(
        0x1000, 0x3000, false, wildcard_permission(kAllPermissionBits));
    CHECK(firewall.write_region(0, foreground, 7).applied);

    const auto background = make_region(
        0x4000, 0x7000, true, wildcard_permission(kAllPermissionBits));
    CHECK(firewall.write_region(1, background, 7).applied);

    const auto in_foreground = make_access(
        7, 0x2000, 0x1000, cbass::AccessOperation::Read);
    const auto foreground_decision = firewall.check_access(in_foreground);
    CHECK(foreground_decision.allowed);
    CHECK(foreground_decision.segments_checked == 1);

    const auto in_background = make_access(
        7, 0x5000, 0x1000, cbass::AccessOperation::Write);
    CHECK(firewall.check_access(in_background).allowed);

    const auto in_hole = make_access(
        7, 0x8000, 0x1000, cbass::AccessOperation::Read);
    const auto hole_decision = firewall.check_access(in_hole);
    CHECK(!hole_decision.allowed);
    CHECK_REASON(hole_decision.reason, cbass::Reason::NoRegion);
    CHECK(hole_decision.fault_page == 0x8000);
}

void test_foreground_precedes_background() {
    cbass::Firewall firewall;

    const auto background = make_region(
        0x1000, 0x7000, true, wildcard_permission(kAllPermissionBits));
    CHECK(firewall.write_region(0, background, 2).applied);

    cbass::RegionConfig foreground = make_region(
        0x2000, 0x2000, false, wildcard_permission(0));
    CHECK(firewall.write_region(1, foreground, 2).applied);

    const auto foreground_hit = make_access(
        2, 0x2000, 0x10, cbass::AccessOperation::Read);
    CHECK(!firewall.check_access(foreground_hit).allowed);

    const auto background_hit = make_access(
        2, 0x3000, 0x10, cbass::AccessOperation::Read);
    CHECK(firewall.check_access(background_hit).allowed);
}

void test_overlap_and_background_uniqueness() {
    cbass::Firewall firewall;

    CHECK(firewall.write_region(
              0,
              make_region(0x1000, 0x1000, false,
                          wildcard_permission(kAllPermissionBits)),
              1)
              .applied);

    const auto overlapping =
        make_region(0x1000, 0x2000, false,
                    wildcard_permission(kAllPermissionBits));
    const auto overlap_result = firewall.write_region(1, overlapping, 1);
    CHECK(!overlap_result.applied);
    CHECK_REASON(overlap_result.reason, cbass::Reason::ForegroundOverlap);
    CHECK(!firewall.region(1).has_value());

    CHECK(firewall.write_region(
              1,
              make_region(0x3000, 0x4000, false,
                          wildcard_permission(kAllPermissionBits)),
              1)
              .applied);

    cbass::RegionConfig shared_page =
        make_region(0x5000, 0x5000, false,
                    wildcard_permission(kAllPermissionBits));
    CHECK(firewall.write_region(2, shared_page, 1).applied);
    cbass::RegionConfig overlapping_shared_page =
        make_region(0x5000, 0x6000, false,
                    wildcard_permission(kAllPermissionBits));
    const auto shared_page_result =
        firewall.write_region(3, overlapping_shared_page, 1);
    CHECK_REASON(shared_page_result.reason,
                 cbass::Reason::ForegroundOverlap);

    CHECK(firewall.write_region(
              3,
              make_region(0x6000, 0x6000, false,
                          wildcard_permission(kAllPermissionBits)),
              1)
              .applied);

    CHECK(firewall.write_region(
              4,
              make_region(0x7000, 0x7000, true,
                          wildcard_permission(kAllPermissionBits)),
              1)
              .applied);
    const auto second_background =
        make_region(0x9000, 0x9000, true,
                    wildcard_permission(kAllPermissionBits));
    const auto second_background_result =
        firewall.write_region(5, second_background, 1);
    CHECK(!second_background_result.applied);
    CHECK_REASON(second_background_result.reason,
                 cbass::Reason::BackgroundConflict);
}

void test_exact_priv_id_overrides_wildcard() {
    cbass::Firewall firewall;

    const std::uint16_t read_only =
        cbass::PermissionRead | cbass::PermissionSecure |
        cbass::PermissionPrivileged | cbass::PermissionData;
    const auto region = make_region(
        0x1000, 0x1000, false, wildcard_permission(kAllPermissionBits),
        exact_permission(0x21, read_only), exact_permission(0x31, 0));
    CHECK(firewall.write_region(0, region, 3).applied);

    const auto exact_read = make_access(
        0x21, 0x1000, 0x10, cbass::AccessOperation::Read);
    CHECK(firewall.check_access(exact_read).allowed);

    const auto exact_write = make_access(
        0x21, 0x1000, 0x10, cbass::AccessOperation::Write);
    const auto exact_write_decision = firewall.check_access(exact_write);
    CHECK(!exact_write_decision.allowed);
    CHECK_REASON(exact_write_decision.reason,
                 cbass::Reason::PermissionDenied);

    const auto other_id_write = make_access(
        0x22, 0x1000, 0x10, cbass::AccessOperation::Write);
    CHECK(firewall.check_access(other_id_write).allowed);

    const auto deny_entry = make_access(
        0x31, 0x1000, 0x10, cbass::AccessOperation::Read);
    CHECK(!firewall.check_access(deny_entry).allowed);

    cbass::RegionConfig contradictory = make_region(
        0x2000, 0x2000, false, exact_permission(0x44, kAllPermissionBits),
        exact_permission(0x44, 0), wildcard_permission(kAllPermissionBits));
    CHECK(firewall.write_region(1, contradictory, 3).applied);
    const auto duplicate_exact =
        make_access(0x44, 0x2000, 0x10, cbass::AccessOperation::Read);
    CHECK(!firewall.check_access(duplicate_exact).allowed);

    const auto zero_id = make_access(
        0, 0x1000, 0x10, cbass::AccessOperation::Read);
    CHECK(firewall.check_access(zero_id).allowed);
}

void test_permission_dimensions() {
    cbass::Firewall firewall;
    const std::uint16_t mask =
        cbass::PermissionRead | cbass::PermissionSecure |
        cbass::PermissionPrivileged | cbass::PermissionData;
    const auto region =
        make_region(0x1000, 0x1000, false, exact_permission(5, mask));
    CHECK(firewall.write_region(0, region, 1).applied);

    auto request = make_access(5, 0x1000, 0x10, cbass::AccessOperation::Read);
    CHECK(firewall.check_access(request).allowed);
    CHECK(required_mask(request) == mask);

    request.operation = cbass::AccessOperation::Write;
    CHECK(!firewall.check_access(request).allowed);

    request.operation = cbass::AccessOperation::Read;
    request.is_secure = false;
    CHECK(!firewall.check_access(request).allowed);

    request.is_secure = true;
    request.is_privileged = false;
    CHECK(!firewall.check_access(request).allowed);

    request.is_privileged = true;
    request.is_debug = true;
    CHECK(!firewall.check_access(request).allowed);

    request.is_debug = false;
    request.operation = cbass::AccessOperation::Execute;
    CHECK(!firewall.check_access(request).allowed);
}

void test_cross_region_atomic_denial() {
    cbass::Firewall firewall;
    CHECK(firewall.write_region(
              0,
              make_region(0x1000, 0x1000, false,
                          wildcard_permission(kAllPermissionBits)),
              1)
              .applied);

    const std::uint16_t read_only =
        cbass::PermissionRead | cbass::PermissionSecure |
        cbass::PermissionPrivileged | cbass::PermissionData;
    const auto second = make_region(
        0x2000, 0x2000, false, wildcard_permission(kAllPermissionBits),
        exact_permission(9, read_only), {});
    CHECK(firewall.write_region(1, second, 1).applied);

    const auto crossing_write =
        make_access(9, 0x1F00, 0x200, cbass::AccessOperation::Write);
    const auto decision = firewall.check_access(crossing_write);
    CHECK(!decision.allowed);
    CHECK_REASON(decision.reason, cbass::Reason::PermissionDenied);
    CHECK(decision.fault_page == 0x2000);
    CHECK(decision.slot_index == 1);
    CHECK(decision.segments_checked == 2);

    const auto crossing_allowed =
        make_access(9, 0x1F00, 0x200, cbass::AccessOperation::Read);
    CHECK(firewall.check_access(crossing_allowed).allowed);

    const auto crossing_into_hole =
        make_access(10, 0x1F00, 0x1200, cbass::AccessOperation::Read);
    const auto hole_decision = firewall.check_access(crossing_into_hole);
    CHECK(!hole_decision.allowed);
    CHECK_REASON(hole_decision.reason, cbass::Reason::NoRegion);
    CHECK(hole_decision.fault_page == 0x3000);
}

void test_foreground_background_crossing_is_atomic() {
    cbass::Firewall firewall;
    CHECK(firewall.write_region(
              0,
              make_region(0x1000, 0x4000, true,
                          wildcard_permission(kAllPermissionBits)),
              1)
              .applied);
    CHECK(firewall.write_region(
              1,
              make_region(0x3000, 0x3000, false, wildcard_permission(0)),
              1)
              .applied);

    const auto crossing =
        make_access(1, 0x2F00, 0x200, cbass::AccessOperation::Read);
    const auto decision = firewall.check_access(crossing);
    CHECK(!decision.allowed);
    CHECK_REASON(decision.reason, cbass::Reason::PermissionDenied);
    CHECK(decision.fault_page == 0x3000);

    const auto background_before_foreground =
        make_access(1, 0x2F00, 0x100, cbass::AccessOperation::Read);
    CHECK(firewall.check_access(background_before_foreground).allowed);
}

void test_address_wrap_is_rejected() {
    cbass::Firewall firewall;
    const std::uint64_t last_page =
        std::numeric_limits<std::uint64_t>::max() & ~(cbass::kPageSize - 1U);
    CHECK(firewall.write_region(
              0,
              make_region(last_page, last_page, false,
                          wildcard_permission(kAllPermissionBits)),
              1)
              .applied);

    const auto wrapping =
        make_access(1, last_page + 0xFF0U, 0x20, cbass::AccessOperation::Read);
    const auto decision = firewall.check_access(wrapping);
    CHECK(!decision.allowed);
    CHECK_REASON(decision.reason, cbass::Reason::AddressOverflow);

    const auto no_wrap =
        make_access(1, last_page + 0xFF0U, 0x0F, cbass::AccessOperation::Read);
    CHECK(firewall.check_access(no_wrap).allowed);
}

void test_lock_is_irreversible() {
    cbass::Firewall firewall;
    const auto region =
        make_region(0x1000, 0x1000, false,
                    wildcard_permission(kAllPermissionBits));
    CHECK(firewall.write_region(0, region, 6).applied);
    CHECK(firewall.lock_region(0, 6).applied);

    const auto range_change =
        firewall.write_range(0, 0x2000, 0x2000, 6);
    CHECK(!range_change.applied);
    CHECK_REASON(range_change.reason, cbass::Reason::RegionLocked);

    const auto permission_change = firewall.write_permission(
        0, 0, wildcard_permission(0), 6);
    CHECK(!permission_change.applied);
    CHECK_REASON(permission_change.reason, cbass::Reason::RegionLocked);

    cbass::Control cleared = region.control;
    cleared.lock = false;
    const auto unlock_attempt = firewall.write_control(0, cleared, 6);
    CHECK(!unlock_attempt.applied);
    CHECK_REASON(unlock_attempt.reason, cbass::Reason::RegionLocked);

    const auto replace_attempt = firewall.write_region(0, region, 6);
    CHECK(!replace_attempt.applied);
    CHECK_REASON(replace_attempt.reason, cbass::Reason::RegionLocked);

    CHECK(firewall.region(0)->start_address == 0x1000);
    CHECK(firewall.region(0)->control.lock);
    CHECK(firewall.violation_count() == 4);
}

void test_channel_owner_can_write_only_owner() {
    cbass::Firewall firewall(4, 0x77);
    const auto region =
        make_region(0x1000, 0x1000, false,
                    wildcard_permission(kAllPermissionBits));

    const auto non_owner_write = firewall.write_region(0, region, 0x78);
    CHECK(!non_owner_write.applied);
    CHECK_REASON(non_owner_write.reason, cbass::Reason::NotOwner);
    CHECK(!firewall.region(0).has_value());
    CHECK(firewall.has_violation());
    CHECK(firewall.last_violation()->type ==
          cbass::ViolationType::ConfigurationWrite);
    CHECK(firewall.last_violation()->reason == cbass::Reason::NotOwner);

    CHECK(firewall.write_region(0, region, 0x77).applied);

    const auto non_owner_permission = firewall.write_permission(
        0, 0, wildcard_permission(0), 0x78);
    CHECK(!non_owner_permission.applied);
    CHECK(firewall.region(0)->permissions[0].mask == kAllPermissionBits);

    const auto non_owner_clear = firewall.clear_violation(0x78);
    CHECK(!non_owner_clear.applied);
    CHECK(firewall.has_violation());
    CHECK(firewall.last_violation()->type ==
          cbass::ViolationType::ViolationClear);

    const auto owner_clear = firewall.clear_violation(0x77);
    CHECK(owner_clear.applied);
    CHECK(!firewall.has_violation());
    CHECK(firewall.violation_count() >= 3);
}

void test_bus_violation_latching() {
    cbass::Firewall firewall;
    const auto region =
        make_region(0x1000, 0x1000, false, wildcard_permission(0));
    CHECK(firewall.write_region(0, region, 0x42).applied);

    const auto denied =
        make_access(0x42, 0x1000, 0x10, cbass::AccessOperation::Read);
    CHECK(!firewall.check_access(denied).allowed);
    CHECK(firewall.has_violation());
    CHECK(firewall.last_violation()->type ==
          cbass::ViolationType::BusAccess);
    CHECK(firewall.last_violation()->reason ==
          cbass::Reason::PermissionDenied);
    CHECK(firewall.last_violation()->requester_priv_id == 0x42);
    CHECK(firewall.last_violation()->address == 0x1000);
    CHECK(firewall.last_violation()->slot_index == 0);
    CHECK(firewall.clear_violation(0x42).applied);
    CHECK(!firewall.has_violation());
}

void test_little_endian_register_codec() {
    std::uint8_t bytes[cbass::kRegionSlotByteCount]{};

    bytes[0] = 0xFF;
    bytes[4] = 0x00;
    bytes[5] = 0x30;
    bytes[6] = 0x00;
    bytes[7] = 0x00;
    bytes[8] = 0x34;
    bytes[9] = 0x12;
    bytes[10] = 0x00;
    bytes[11] = 0x00;
    bytes[12] = 0x00;
    bytes[13] = 0x50;
    bytes[14] = 0x00;
    bytes[15] = 0x00;
    bytes[16] = 0x34;
    bytes[17] = 0x12;
    bytes[18] = 0x00;
    bytes[19] = 0x00;

    bytes[20] = 0x42;
    bytes[21] = 0xFF;
    bytes[22] = 0x01;
    bytes[23] = 0x00;

    const auto decoded = cbass::decode_region_slot_le(
        bytes, cbass::kRegionSlotByteCount);
    CHECK(decoded.ok);
    CHECK(decoded.region.control.enable);
    CHECK(decoded.region.control.lock);
    CHECK(decoded.region.control.background);
    CHECK(decoded.region.control.cacheable);
    CHECK(decoded.region.control.report_secure_violation);
    CHECK(decoded.region.control.report_nonsecure_violation);
    CHECK(decoded.region.control.report_privilege_violation);
    CHECK(decoded.region.control.report_debug_violation);
    CHECK(decoded.region.start_address == 0x123400003000ULL);
    CHECK(decoded.region.end_address == 0x123400005000ULL);
    CHECK(decoded.region.permissions[0].priv_id == 0x42);
    CHECK(decoded.region.permissions[0].mask == 0x01FF);
    CHECK(decoded.region.permissions[0].configured);

    const auto short_image =
        cbass::decode_region_slot_le(bytes, cbass::kRegionSlotByteCount - 1);
    CHECK(!short_image.ok);
    CHECK(short_image.error == cbass::DecodeError::ImageTooShort);

    const auto encoded = cbass::encode_region_slot_le(decoded.region);
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        CHECK(encoded[index] == bytes[index]);
    }

    const auto decoded_again = cbass::decode_region_slot_le(
        encoded.data(), encoded.size());
    CHECK(decoded_again.ok);
    CHECK(decoded_again.region.start_address ==
          decoded.region.start_address);
    CHECK(decoded_again.region.permissions[0].mask ==
          decoded.region.permissions[0].mask);
}

void test_region_validation_is_atomic() {
    cbass::Firewall firewall;
    cbass::RegionConfig unaligned =
        make_region(0x1001, 0x1000, false,
                    wildcard_permission(kAllPermissionBits));
    const auto unaligned_result = firewall.write_region(0, unaligned, 1);
    CHECK(!unaligned_result.applied);
    CHECK_REASON(unaligned_result.reason,
                 cbass::Reason::StartAddressUnaligned);
    CHECK(!firewall.region(0).has_value());

    cbass::RegionConfig unaligned_end =
        make_region(0x1000, 0x1FFF, false,
                    wildcard_permission(kAllPermissionBits));
    const auto unaligned_end_result =
        firewall.write_region(0, unaligned_end, 1);
    CHECK(!unaligned_end_result.applied);
    CHECK_REASON(unaligned_end_result.reason,
                 cbass::Reason::EndAddressUnaligned);

    cbass::RegionConfig backwards =
        make_region(0x2000, 0x1000, false,
                    wildcard_permission(kAllPermissionBits));
    const auto backwards_result = firewall.write_region(0, backwards, 1);
    CHECK(!backwards_result.applied);
    CHECK_REASON(backwards_result.reason, cbass::Reason::StartAfterEnd);

    const auto zero_length =
        make_access(1, 0x1000, 0, cbass::AccessOperation::Read);
    const auto zero_decision = firewall.check_access(zero_length);
    CHECK(!zero_decision.allowed);
    CHECK_REASON(zero_decision.reason, cbass::Reason::InvalidLength);
}

}  // namespace

int main() {
    test_foreground_background_arbitration();
    test_foreground_precedes_background();
    test_overlap_and_background_uniqueness();
    test_exact_priv_id_overrides_wildcard();
    test_permission_dimensions();
    test_cross_region_atomic_denial();
    test_foreground_background_crossing_is_atomic();
    test_address_wrap_is_rejected();
    test_lock_is_irreversible();
    test_channel_owner_can_write_only_owner();
    test_bus_violation_latching();
    test_little_endian_register_codec();
    test_region_validation_is_atomic();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "All CBASS firewall tests passed\n";
    return 0;
}

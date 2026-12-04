#include "cheri/concentrate.h"

#include <cstdint>
#include <iostream>
#include <iterator>
#include <string_view>
#include <vector>

namespace {

struct TestCase {
    const char* name;
    void (*fn)();
};

int failures = 0;
int checks = 0;

void check(bool condition, std::string_view expression, const char* file,
           int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << file << ":" << line << ": check failed: " << expression
                  << "\n";
    }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

cheri::Capability root(std::uint64_t address, std::uint64_t base,
                       std::uint64_t top,
                       cheri::PermSet permissions = cheri::perm::All,
                       std::uint16_t otype = cheri::kOtypeNone) {
    return cheri::CapabilityArbiter::make_root(
        address, cheri::Address65::from_u64(base),
        cheri::Address65::from_u64(top), permissions, otype);
}

void test_cross_window_corrections() {
    const auto cap = root(0x4000, 0x3000, 0x5000);
    CHECK(cap.valid());

    const auto decoded = cap.decoded();
    CHECK(decoded.base == cheri::Address65::from_u64(0x3000));
    CHECK(decoded.top == cheri::Address65::from_u64(0x5000));
    CHECK(decoded.exponent == 0);
    CHECK(decoded.c_b == -1);
    CHECK(decoded.c_t == 0);
    CHECK(decoded.representable.base == 0x2000);
    CHECK(decoded.representable.length == 0x4000);
    CHECK(!decoded.representable.wraps);
    CHECK(decoded.representable.contains(0x4000));
}

void test_l_carry_reconstructs_window_end() {
    const auto cap = root(0x3fff, 0x3fff, 0x4000);
    CHECK(cap.valid());

    const auto decoded = cap.decoded();
    CHECK(decoded.base == cheri::Address65::from_u64(0x3fff));
    CHECK(decoded.top == cheri::Address65::from_u64(0x4000));
    CHECK(decoded.l_carry == 1);
    CHECK(decoded.c_t == 1);
    CHECK(decoded.b == 0x3fff);
    CHECK(decoded.t == 0);
}

void test_full_address_space_has_65_bit_top() {
    const auto cap = cheri::CapabilityArbiter::make_root(
        0, cheri::Address65::from_u64(0),
        cheri::Address65::address_space_end());
    CHECK(cap.valid());

    const auto decoded = cap.decoded();
    CHECK(decoded.base == cheri::Address65::from_u64(0));
    CHECK(decoded.top == cheri::Address65::address_space_end());
    CHECK(decoded.top.carry);
    CHECK(decoded.representable.full);
    CHECK(decoded.contains(0));
    CHECK(decoded.contains(UINT64_MAX));

    const auto high_cap = cheri::CapabilityArbiter::make_root(
        UINT64_MAX, cheri::Address65::from_u64(0),
        cheri::Address65::address_space_end());
    CHECK(high_cap.valid());
    CHECK(high_cap.decoded().contains(UINT64_MAX));
}

void test_internal_exponent_masks_low_mantissa_bits() {
    cheri::CompressedBounds bounds;
    bounds.ie = true;
    bounds.e = 0;
    bounds.b = 0x3003;
    bounds.t = 0x0fff;

    const auto decoded = cheri::Concentrate::decode(0x3800, bounds);
    CHECK(!decoded.malformed);
    CHECK(decoded.internal_exponent);
    CHECK(decoded.b == 0x3000);
    CHECK(decoded.t == 0x0ff8);
}

void test_address_arithmetic_respects_representable_window() {
    auto cap = root(0x4000, 0x3000, 0x5000);
    CHECK(cap.valid());

    const auto outside_actual = cheri::CapabilityArbiter::CAddOffset(cap, 0x1fff);
    CHECK(outside_actual.ok);
    CHECK(outside_actual.capability.tag);
    CHECK(outside_actual.capability.address == 0x5fff);
    CHECK(!outside_actual.capability.in_bounds(0x5fff));

    const auto outside_representable =
        cheri::CapabilityArbiter::CAddOffset(cap, 0x2000);
    CHECK(!outside_representable.ok);
    CHECK(!outside_representable.capability.tag);
    CHECK(outside_representable.error == cheri::ErrorCode::NotRepresentable);

    const auto below = cheri::CapabilityArbiter::CAddOffset(cap, -0x2000);
    CHECK(below.ok);
    CHECK(below.capability.address == 0x2000);

    const auto below_representable =
        cheri::CapabilityArbiter::CAddOffset(cap, -0x2001);
    CHECK(!below_representable.ok);
    CHECK(!below_representable.capability.tag);
}

void test_inexact_bounds_round_outward_but_stay_in_parent() {
    const auto parent = root(0x8000, 0x0000, 0x10000);
    CHECK(parent.valid());

    const auto child = cheri::CapabilityArbiter::CSetBounds(
        parent, cheri::Address65::from_u64(0x2001),
        cheri::Address65::from_u64(0x9001), false);
    CHECK(child.ok);
    CHECK(child.capability.valid());

    const auto decoded = child.capability.decoded();
    CHECK(decoded.base <= cheri::Address65::from_u64(0x2001));
    CHECK(decoded.top >= cheri::Address65::from_u64(0x9001));
    CHECK(decoded.base >= cheri::Address65::from_u64(0x0000));
    CHECK(decoded.top <= cheri::Address65::from_u64(0x10000));
}

void test_setbounds_rejects_parent_expansion() {
    const auto parent = root(0x8000, 0x0000, 0x10000);
    CHECK(parent.valid());

    const auto expanded = cheri::CapabilityArbiter::CSetBounds(
        parent, cheri::Address65::from_u64(0x8000),
        cheri::Address65::from_u64(0x12000), false);
    CHECK(!expanded.ok);
    CHECK(!expanded.capability.tag);
    CHECK(expanded.error == cheri::ErrorCode::NotMonotonic);

    const auto backwards = cheri::CapabilityArbiter::CSetBounds(
        parent, cheri::Address65::from_u64(0x10000),
        cheri::Address65::from_u64(0x8000), false);
    CHECK(!backwards.ok);
    CHECK(backwards.error == cheri::ErrorCode::OutOfBounds);
}

void test_setbounds_exact_rejects_unaligned_oversize_window() {
    const auto parent = root(0x80000, 0x00000, 0x100000);
    CHECK(parent.valid());

    const auto exact_ok = cheri::CSetBoundsExact(
        parent, cheri::Address65::from_u64(0x40000),
        cheri::Address65::from_u64(0x80000));
    CHECK(exact_ok.ok);
    CHECK(exact_ok.capability.valid());
    CHECK(exact_ok.capability.decoded().base ==
          cheri::Address65::from_u64(0x40000));
    CHECK(exact_ok.capability.decoded().top ==
          cheri::Address65::from_u64(0x80000));

    const auto exact = cheri::CapabilityArbiter::CSetBoundsExact(
        parent, cheri::Address65::from_u64(0x30001),
        cheri::Address65::from_u64(0x70001));
    CHECK(!exact.ok);
    CHECK(!exact.capability.tag);
    CHECK(exact.error == cheri::ErrorCode::NotExact ||
          exact.error == cheri::ErrorCode::UnrepresentableBounds);
}

void test_candperm_only_shrinks() {
    const auto source =
        root(0x1000, 0x1000, 0x2000, cheri::perm::Read | cheri::perm::Write);
    CHECK(source.valid());

    const auto narrowed =
        cheri::CapabilityArbiter::CAndPerm(source, cheri::perm::Read);
    CHECK(narrowed.ok);
    CHECK(narrowed.capability.tag);
    CHECK(narrowed.capability.permissions == cheri::perm::Read);

    const auto widened = cheri::CapabilityArbiter::CAndPerm(
        source, cheri::perm::Read | cheri::perm::Execute);
    CHECK(!widened.ok);
    CHECK(!widened.capability.tag);
    CHECK(widened.error == cheri::ErrorCode::PermissionDenied);
}

void test_sealed_capability_cannot_change_bounds_or_permissions() {
    const auto data_key =
        root(0x10000, 0x10000, 0x11000,
             cheri::perm::Seal | cheri::perm::Unseal, cheri::kOtypeData);
    CHECK(data_key.valid());

    const auto source = root(0x10000, 0x10000, 0x11000);
    CHECK(source.valid());
    const auto sealed = cheri::CapabilityArbiter::CSeal(source, data_key);
    CHECK(sealed.ok);
    CHECK(sealed.capability.sealed);

    const auto bounds = cheri::CapabilityArbiter::CSetBounds(
        sealed.capability, cheri::Address65::from_u64(0x10000),
        cheri::Address65::from_u64(0x10800), false);
    CHECK(!bounds.ok);
    CHECK(!bounds.capability.tag);
    CHECK(bounds.error == cheri::ErrorCode::SealedCapability);

    const auto perms =
        cheri::CapabilityArbiter::CAndPerm(sealed.capability, cheri::perm::Read);
    CHECK(!perms.ok);
    CHECK(!perms.capability.tag);
    CHECK(perms.error == cheri::ErrorCode::SealedCapability);
}

void test_sealing_requires_exact_type_match() {
    const auto data_key =
        root(0x10000, 0x10000, 0x11000,
             cheri::perm::Seal | cheri::perm::Unseal,
             cheri::kOtypeData);
    const auto wrong_key =
        root(0x20000, 0x20000, 0x21000, cheri::perm::Unseal,
             cheri::kOtypeSecret);
    const auto no_unseal_key =
        root(0x30000, 0x30000, 0x31000, cheri::perm::Seal,
             cheri::kOtypeData);
    CHECK(data_key.valid());
    CHECK(wrong_key.valid());

    const auto source = root(0x10000, 0x10000, 0x11000);
    const auto sealed = cheri::CapabilityArbiter::CSeal(source, data_key);
    CHECK(sealed.ok);

    const auto unsealed =
        cheri::CapabilityArbiter::CUnseal(sealed.capability, data_key);
    CHECK(unsealed.ok);
    CHECK(unsealed.capability.tag);
    CHECK(!unsealed.capability.sealed);

    const auto mismatch =
        cheri::CapabilityArbiter::CUnseal(sealed.capability, wrong_key);
    CHECK(!mismatch.ok);
    CHECK(!mismatch.capability.tag);
    CHECK(mismatch.error == cheri::ErrorCode::TypeMismatch);

    const auto no_permission =
        cheri::CapabilityArbiter::CUnseal(sealed.capability, no_unseal_key);
    CHECK(!no_permission.ok);
    CHECK(!no_permission.capability.tag);
    CHECK(no_permission.error == cheri::ErrorCode::PermissionDenied);
}

void test_sentry_requires_execute_only_code_domain() {
    const auto sentry_key =
        root(0x10000, 0x10000, 0x11000,
             cheri::perm::Seal | cheri::perm::Unseal, cheri::kOtypeSentry);
    CHECK(sentry_key.valid());

    const auto code = root(0x10000, 0x10000, 0x11000,
                           cheri::perm::Execute | cheri::perm::Invoke);
    CHECK(code.valid());
    const auto sentry = cheri::CapabilityArbiter::CSealSentry(code, sentry_key);
    CHECK(sentry.ok);
    CHECK(sentry.capability.sealed);
    CHECK(sentry.capability.otype == cheri::kOtypeSentry);

    const auto invoked =
        cheri::CapabilityArbiter::CInvoke(sentry.capability);
    CHECK(invoked.ok);
    CHECK(invoked.entry == 0x10000);

    const auto unsealed_invoke =
        cheri::CapabilityArbiter::CInvoke(code);
    CHECK(!unsealed_invoke.ok);
    CHECK(unsealed_invoke.error == cheri::ErrorCode::NotSentry);
}

void test_data_capability_cannot_masquerade_as_sentry() {
    const auto sentry_key =
        root(0x10000, 0x10000, 0x11000,
             cheri::perm::Seal | cheri::perm::Unseal, cheri::kOtypeSentry);
    CHECK(sentry_key.valid());

    const auto data = root(
        0x20000, 0x20000, 0x21000,
        cheri::perm::Read | cheri::perm::Write | cheri::perm::Execute |
            cheri::perm::Invoke | cheri::perm::Seal);
    CHECK(data.valid());

    // A generic seal can assign a sentry object type to a data capability,
    // but invoking it must still fail because it retains data authority.
    const auto forged = cheri::CapabilityArbiter::CSeal(data, sentry_key);
    CHECK(forged.ok);
    CHECK(forged.capability.sealed);
    CHECK(forged.capability.otype == cheri::kOtypeSentry);
    const auto invoked =
        cheri::CapabilityArbiter::CInvoke(forged.capability);
    CHECK(!invoked.ok);
    CHECK(invoked.error == cheri::ErrorCode::NotSentry);

    const auto through_sentry_path =
        cheri::CapabilityArbiter::CSealSentry(data, sentry_key);
    CHECK(!through_sentry_path.ok);
    CHECK(!through_sentry_path.capability.tag);
    CHECK(through_sentry_path.error == cheri::ErrorCode::NotSentry);
}

void test_sealed_secret_is_not_readable_or_invokeable() {
    const auto secret_key =
        root(0x10000, 0x10000, 0x11000,
             cheri::perm::Seal | cheri::perm::Unseal, cheri::kOtypeSecret);
    const auto wrong_key =
        root(0x20000, 0x20000, 0x21000, cheri::perm::Unseal,
             cheri::kOtypeData);
    CHECK(secret_key.valid());

    const auto secret =
        root(0x10000, 0x10000, 0x11000,
             cheri::perm::Read | cheri::perm::Write | cheri::perm::Seal);
    const auto sealed = cheri::CapabilityArbiter::CSeal(secret, secret_key);
    CHECK(sealed.ok);

    CHECK(!cheri::CapabilityArbiter::can_access(
        sealed.capability, cheri::AccessKind::Read, 0x10000, 1));
    CHECK(!cheri::CapabilityArbiter::can_access(
        sealed.capability, cheri::AccessKind::Write, 0x10000, 1));
    const auto invoked =
        cheri::CapabilityArbiter::CInvoke(sealed.capability);
    CHECK(!invoked.ok);
    CHECK(invoked.error == cheri::ErrorCode::NotSentry);

    const auto wrong_unseal =
        cheri::CapabilityArbiter::CUnseal(sealed.capability, wrong_key);
    CHECK(!wrong_unseal.ok);
    CHECK(wrong_unseal.error == cheri::ErrorCode::TypeMismatch);
}

void test_access_checks_bounds_and_permissions() {
    const auto data = root(0x10000, 0x10000, 0x11000,
                           cheri::perm::Read | cheri::perm::Write);
    CHECK(cheri::CapabilityArbiter::can_access(
        data, cheri::AccessKind::Read, 0x10000, 0x1000));
    CHECK(!cheri::CapabilityArbiter::can_access(
        data, cheri::AccessKind::Read, 0x10fff, 2));
    CHECK(!cheri::CapabilityArbiter::can_access(
        data, cheri::AccessKind::Execute, 0x10000, 1));
    CHECK(!cheri::CapabilityArbiter::can_access(
        data, cheri::AccessKind::Read, 0x0fff, 1));
}

const std::vector<TestCase>& test_cases() {
    static const TestCase cases[] = {
        {"cross-window corrections", test_cross_window_corrections},
        {"L_carry reconstruction", test_l_carry_reconstructs_window_end},
        {"65-bit top", test_full_address_space_has_65_bit_top},
        {"internal exponent precision", test_internal_exponent_masks_low_mantissa_bits},
        {"representable arithmetic", test_address_arithmetic_respects_representable_window},
        {"inexact outward rounding", test_inexact_bounds_round_outward_but_stay_in_parent},
        {"non-monotonic bounds", test_setbounds_rejects_parent_expansion},
        {"exact unrepresentable bounds", test_setbounds_exact_rejects_unaligned_oversize_window},
        {"CAndPerm monotonicity", test_candperm_only_shrinks},
        {"sealed modification", test_sealed_capability_cannot_change_bounds_or_permissions},
        {"exact sealing type", test_sealing_requires_exact_type_match},
        {"sentry domain", test_sentry_requires_execute_only_code_domain},
        {"data masquerade", test_data_capability_cannot_masquerade_as_sentry},
        {"sealed secret", test_sealed_secret_is_not_readable_or_invokeable},
        {"access checks", test_access_checks_bounds_and_permissions},
    };
    static const std::vector<TestCase> result(
        std::begin(cases), std::end(cases));
    return result;
}

}  // namespace

int main() {
    for (const auto& test : test_cases()) {
        test.fn();
    }
    if (failures != 0) {
        std::cerr << failures << " of " << checks << " checks failed\n";
        return 1;
    }
    std::cout << "all " << checks << " checks passed\n";
    return 0;
}

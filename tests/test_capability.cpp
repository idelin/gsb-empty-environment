#include "gsb/capability_system.hpp"

#include <cstdio>
#include <exception>
#include <functional>
#include <algorithm>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace gsb;

namespace {

struct TestCase {
    std::string name;
    std::function<void()> run;
};

std::vector<TestCase>& test_cases() {
    static std::vector<TestCase> cases;
    return cases;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*test)()) {
        test_cases().push_back(TestCase{name, [test] { test(); }});
    }
};

CPtr pack_path(std::initializer_list<CPtrStep> path) {
    const CPtrPackingResult packed = encode_cptr(path);
    if (packed.error != ErrorCode::Ok) {
        throw std::runtime_error("test CPtr encoding failed: " +
                                 std::string(error_code_name(packed.error)));
    }
    return packed.cptr;
}

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", file, line, expression);
        throw std::runtime_error("check failed");
    }
}

} // namespace

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

#define GSB_TEST(name)                                                                 \
    static void gsb_test_##name();                                                     \
    static const TestRegistrar gsb_registrar_##name(#name, &gsb_test_##name);          \
    static void gsb_test_##name()

GSB_TEST(multi_level_cptr_addresses_terminal_capability) {
    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{8, 8, 0x5A});
    const CNodeId child = system.create_cnode(CNodeConfig{4, 4, 0xA});
    CHECK(system.set_root(root) == ErrorCode::Ok);

    const CapId child_cap = system.install_cnode(root, 2, child);
    CHECK(child_cap != kInvalidId);
    const CapId untyped_cap =
        system.install_untyped(root, 1, 0x100000000ULL, 20);
    CHECK(untyped_cap != kInvalidId);

    const CPtr untyped_cptr = pack_path({CPtrStep{8, 0x5A, 8, 1}});
    RetypeRequest retype_request;
    retype_request.untyped_cptr = untyped_cptr;
    retype_request.target_type = CapabilityType::Frame;
    retype_request.count = 1;
    retype_request.destination_cnode = child;
    retype_request.first_slot = 3;
    const RetypeOutcome retype = system.retype(retype_request);
    CHECK(retype.ok());
    CHECK(retype.cap_ids.size() == 1);
    CHECK(retype.aligned_offset == 0);
    CHECK(retype.end_offset == 4096);

    const CPtr target_cptr = pack_path({
        CPtrStep{8, 0x5A, 8, 2},
        CPtrStep{4, 0xA, 4, 3},
    });
    const LookupResult lookup = system.lookup(target_cptr);
    CHECK(lookup.ok());
    CHECK(lookup.cap_id == retype.cap_ids.front());
    CHECK(lookup.cnode_id == child);
    CHECK(lookup.slot == 3);
    CHECK(lookup.level == 2);

    const CapabilityInfo info = system.capability(lookup.cap_id);
    CHECK(info.alive);
    CHECK(info.type == CapabilityType::Frame);
    CHECK(info.rights == Rights::All);
    CHECK(info.object_id == retype.object_ids.front());
    CHECK(system.verify_integrity().ok);
}

GSB_TEST(cnode_configuration_rejects_unsafe_widths_and_guard_values) {
    const CNodeConfig radix_64{64, 0, 0};
    const CNodeConfig radix_over_limit{21, 0, 0};
    const CNodeConfig guard_64{20, 64, 0};
    const CNodeConfig guard_value_overflow{0, 4, 0x10};
    const CNodeConfig zero_guard{0, 0, 0};
    const CNodeConfig fitting_guard{8, 8, 0xFF};
    CHECK(!radix_64.valid());
    CHECK(!radix_over_limit.valid());
    CHECK(guard_64.valid());
    CHECK(!guard_value_overflow.valid());
    CHECK(zero_guard.valid());
    CHECK(fitting_guard.valid());

    CapabilitySystem system;
    ErrorCode error = ErrorCode::Ok;
    CHECK(system.create_cnode(radix_64, &error) == kInvalidId);
    CHECK(error == ErrorCode::InvalidCNodeConfiguration);

    error = ErrorCode::Ok;
    CHECK(system.create_cnode(guard_value_overflow, &error) == kInvalidId);
    CHECK(error == ErrorCode::InvalidCNodeConfiguration);
}

GSB_TEST(zero_guard_bits_are_compared_as_zero) {
    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{4, 0, 0});
    const CapId untyped_cap =
        system.install_untyped(root, 0, 0x200000000ULL, 16);
    CHECK(untyped_cap != kInvalidId);

    const CPtr cptr = pack_path({CPtrStep{0, 0, 4, 0}});
    const LookupResult lookup = system.lookup(cptr);
    CHECK(lookup.ok());
    CHECK(lookup.cap_id == untyped_cap);
    CHECK(lookup.level == 1);

    const CNodeId guarded_child = system.create_cnode(CNodeConfig{4, 0, 0});
    CHECK(system.install_cnode(root, 1, guarded_child) != kInvalidId);
    RetypeRequest request;
    request.untyped_cptr = cptr;
    request.target_type = CapabilityType::Notification;
    request.count = 1;
    request.destination_cnode = guarded_child;
    request.first_slot = 2;
    const RetypeOutcome retype = system.retype(request);
    CHECK(retype.ok());

    const CPtr nested_cptr = pack_path({
        CPtrStep{0, 0, 4, 1},
        CPtrStep{0, 0, 4, 2},
    });
    const LookupResult nested = system.lookup(nested_cptr);
    CHECK(nested.ok());
    CHECK(nested.cap_id == retype.cap_ids.front());
    CHECK(nested.level == 2);
}

GSB_TEST(guard_mismatch_is_rejected_at_each_level) {
    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{8, 8, 0x5A});
    const CNodeId child = system.create_cnode(CNodeConfig{4, 4, 0xA});
    system.install_cnode(root, 2, child);
    system.install_untyped(root, 1, 0x300000000ULL, 20);

    const CPtr wrong_root_guard = pack_path({CPtrStep{8, 0x5B, 8, 2}});
    const LookupResult root_failure = system.lookup(wrong_root_guard);
    CHECK(root_failure.error == LookupError::GuardMismatch);
    CHECK(root_failure.level == 1);
    CHECK(root_failure.cap_id == kInvalidId);

    const CPtr wrong_child_guard = pack_path({
        CPtrStep{8, 0x5A, 8, 2},
        CPtrStep{4, 0xB, 4, 3},
    });
    const LookupResult child_failure = system.lookup(wrong_child_guard);
    CHECK(child_failure.error == LookupError::GuardMismatch);
    CHECK(child_failure.level == 2);
    CHECK(child_failure.cnode_id == child);
}

GSB_TEST(insufficient_remaining_bits_and_exact_boundary) {
    CapabilitySystem root_only;
    const CNodeId wide_root = root_only.create_cnode(CNodeConfig{5, 60, 0});
    CHECK(wide_root != kInvalidId);
    const LookupResult initial_overflow = root_only.lookup(0xFFFFFFFFFFFFFFFFULL);
    CHECK(initial_overflow.error ==
          LookupError::InsufficientRemainingBits);
    CHECK(initial_overflow.level == 1);

    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{8, 16, 0x1234});
    const CNodeId too_wide_child =
        system.create_cnode(CNodeConfig{9, 32, 0xABCD1234});
    system.install_cnode(root, 0, too_wide_child);

    const CPtr reach_child = pack_path({CPtrStep{16, 0x1234, 8, 0}});
    const LookupResult too_wide = system.lookup(reach_child);
    CHECK(too_wide.error == LookupError::InsufficientRemainingBits);
    CHECK(too_wide.level == 2);
    CHECK(too_wide.remaining_bits == 40);

    const CNodeId exact_child = system.create_cnode(CNodeConfig{8, 32, 0});
    system.install_cnode(root, 1, exact_child);
    const CNodeId terminal_cnode =
        system.create_cnode(CNodeConfig{2, 0, 0});
    const CapId terminal_cap =
        system.install_cnode(exact_child, 0, terminal_cnode);
    const CPtr reach_exact = pack_path({
        CPtrStep{16, 0x1234, 8, 1},
        CPtrStep{32, 0, 8, 0},
    });
    const LookupResult exact = system.lookup(reach_exact);
    CHECK(exact.ok());
    CHECK(exact.cap_id == terminal_cap);
    CHECK(exact.level == 2);
    CHECK(exact.remaining_bits == 0);
}

GSB_TEST(cnode_cycle_and_depth_limit_are_blocked) {
    CapabilitySystem cyclic_system(LookupOptions{100});
    const CNodeId node_a = cyclic_system.create_cnode(CNodeConfig{1, 0, 0});
    const CNodeId node_b = cyclic_system.create_cnode(CNodeConfig{1, 0, 0});
    CHECK(cyclic_system.install_cnode(node_a, 0, node_b) != kInvalidId);
    CHECK(cyclic_system.install_cnode(node_b, 0, node_a) != kInvalidId);

    const LookupResult cycle = cyclic_system.lookup(0);
    CHECK(cycle.error == LookupError::CNodeCycle);

    CapabilitySystem chain_system(LookupOptions{64});
    std::vector<CNodeId> chain;
    for (int i = 0; i < 10; ++i) {
        chain.push_back(chain_system.create_cnode(CNodeConfig{1, 0, 0}));
    }
    for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
        CHECK(chain_system.install_cnode(chain[i], 0, chain[i + 1]) !=
              kInvalidId);
    }

    const LookupResult limited =
        chain_system.lookup(chain.front(), 0, LookupOptions{3});
    CHECK(limited.error == LookupError::DepthLimitExceeded);
    CHECK(limited.level == 3);

    const LookupResult full_chain = chain_system.lookup(0);
    CHECK(full_chain.error == LookupError::SlotEmpty);
    CHECK(full_chain.level == 10);
}

GSB_TEST(untyped_alignment_overflow_and_space_exhaustion) {
    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{8, 0, 0});
    const CapId untyped_cap =
        system.install_untyped(root, 0, 0x40000000ULL, 13);
    CHECK(untyped_cap != kInvalidId);
    const CPtr untyped_cptr = pack_path({CPtrStep{0, 0, 8, 0}});

    RetypeRequest first;
    first.untyped_cptr = untyped_cptr;
    first.target_type = CapabilityType::OtherKernelObject;
    first.count = 1;
    first.destination_cnode = root;
    first.first_slot = 1;
    first.layout = ObjectLayout{32, 32};
    const RetypeOutcome first_out = system.retype(first);
    CHECK(first_out.ok());
    CHECK(first_out.aligned_offset == 0);
    CHECK(first_out.end_offset == 32);
    CHECK(system.untyped(1).free_index == 32);

    RetypeRequest occupied_destination;
    occupied_destination.untyped_cptr = untyped_cptr;
    occupied_destination.target_type = CapabilityType::OtherKernelObject;
    occupied_destination.count = 1;
    occupied_destination.destination_cnode = root;
    occupied_destination.first_slot = 1;
    occupied_destination.layout = ObjectLayout{32, 32};
    const RetypeOutcome occupied_out = system.retype(occupied_destination);
    CHECK(!occupied_out.ok());
    CHECK(occupied_out.error == ErrorCode::SlotOccupied);
    CHECK(system.untyped(1).free_index == 32);

    RetypeRequest aligned;
    aligned.untyped_cptr = untyped_cptr;
    aligned.target_type = CapabilityType::OtherKernelObject;
    aligned.count = 1;
    aligned.destination_cnode = root;
    aligned.first_slot = 2;
    aligned.layout = ObjectLayout{128, 128};
    const RetypeOutcome aligned_out = system.retype(aligned);
    CHECK(aligned_out.ok());
    CHECK(aligned_out.aligned_offset == 128);
    CHECK(aligned_out.end_offset == 256);
    CHECK(system.untyped(1).free_index == 256);

    RetypeRequest frame;
    frame.untyped_cptr = untyped_cptr;
    frame.target_type = CapabilityType::Frame;
    frame.count = 1;
    frame.destination_cnode = root;
    frame.first_slot = 3;
    const RetypeOutcome frame_out = system.retype(frame);
    CHECK(frame_out.ok());
    CHECK(frame_out.aligned_offset == 4096);
    CHECK(frame_out.end_offset == 8192);

    RetypeRequest exhausted;
    exhausted.untyped_cptr = untyped_cptr;
    exhausted.target_type = CapabilityType::Frame;
    exhausted.count = 1;
    exhausted.destination_cnode = root;
    exhausted.first_slot = 4;
    const RetypeOutcome exhausted_out = system.retype(exhausted);
    CHECK(!exhausted_out.ok());
    CHECK(exhausted_out.error == ErrorCode::OutOfSpace);
    CHECK(system.untyped(1).free_index == 8192);

    RetypeRequest overflow;
    overflow.untyped_cptr = untyped_cptr;
    overflow.target_type = CapabilityType::Frame;
    overflow.count = std::numeric_limits<std::uint64_t>::max();
    overflow.destination_cnode = root;
    overflow.first_slot = 5;
    const RetypeOutcome overflow_out = system.retype(overflow);
    CHECK(!overflow_out.ok());
    CHECK(overflow_out.error == ErrorCode::Overflow);

    CHECK(system.verify_integrity().ok);
}

GSB_TEST(mint_enforces_rights_monotonicity_and_badge_immutability) {
    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{8, 0, 0});
    system.install_untyped(root, 0, 0x50000000ULL, 16);
    const CPtr untyped_cptr = pack_path({CPtrStep{0, 0, 8, 0}});

    RetypeRequest endpoint_request;
    endpoint_request.untyped_cptr = untyped_cptr;
    endpoint_request.target_type = CapabilityType::Endpoint;
    endpoint_request.count = 1;
    endpoint_request.destination_cnode = root;
    endpoint_request.first_slot = 1;
    const RetypeOutcome endpoint = system.retype(endpoint_request);
    CHECK(endpoint.ok());
    const CPtr endpoint_cptr = pack_path({CPtrStep{0, 0, 8, 1}});

    const CNodeId copies = system.create_cnode(CNodeConfig{8, 0, 0});
    CHECK(system.install_cnode(root, 2, copies) != kInvalidId);

    MintRequest mint_badged;
    mint_badged.source_cptr = endpoint_cptr;
    mint_badged.destination_cnode = copies;
    mint_badged.destination_slot = 0;
    mint_badged.rights = Rights::All;
    mint_badged.badge = 0x1234;
    const DeriveOutcome badged = system.mint(mint_badged);
    CHECK(badged.ok());
    const CapabilityInfo badged_info = system.capability(badged.cap_id);
    CHECK(badged_info.badge == 0x1234);
    CHECK(badged_info.rights == Rights::All);
    CHECK(badged_info.parent == endpoint.cap_ids.front());

    const CPtr badged_cptr = pack_path({
        CPtrStep{0, 0, 8, 2},
        CPtrStep{0, 0, 8, 0},
    });

    MintRequest tamper_badge;
    tamper_badge.source_cptr = badged_cptr;
    tamper_badge.destination_cnode = copies;
    tamper_badge.destination_slot = 1;
    tamper_badge.rights = Rights::All;
    tamper_badge.badge = 0x5678;
    const DeriveOutcome tampered = system.mint(tamper_badge);
    CHECK(!tampered.ok());
    CHECK(tampered.error == ErrorCode::BadgeModification);
    CHECK(system.cnode(copies).occupied_slots == 1);

    MintRequest preserve_badge_downgrade;
    preserve_badge_downgrade.source_cptr = badged_cptr;
    preserve_badge_downgrade.destination_cnode = copies;
    preserve_badge_downgrade.destination_slot = 1;
    preserve_badge_downgrade.rights = Rights::Write;
    preserve_badge_downgrade.badge = 0x1234;
    const DeriveOutcome downgraded = system.mint(preserve_badge_downgrade);
    CHECK(downgraded.ok());
    CHECK(system.capability(downgraded.cap_id).rights == Rights::Write);
    CHECK(system.capability(downgraded.cap_id).badge == 0x1234);

    const CPtr write_only_cptr = pack_path({
        CPtrStep{0, 0, 8, 2},
        CPtrStep{0, 0, 8, 1},
    });
    MintRequest escalate_rights;
    escalate_rights.source_cptr = write_only_cptr;
    escalate_rights.destination_cnode = copies;
    escalate_rights.destination_slot = 2;
    escalate_rights.rights = Rights::Read | Rights::Grant;
    escalate_rights.badge = 0x1234;
    const DeriveOutcome escalation = system.mint(escalate_rights);
    CHECK(!escalation.ok());
    CHECK(escalation.error == ErrorCode::RightsEscalation);

    CopyRequest copy_read;
    copy_read.source_cptr = endpoint_cptr;
    copy_read.destination_cnode = copies;
    copy_read.destination_slot = 3;
    copy_read.rights = Rights::Read;
    const DeriveOutcome read_copy = system.copy(copy_read);
    CHECK(read_copy.ok());
    CHECK(system.capability(read_copy.cap_id).rights == Rights::Read);
    CHECK(system.capability(read_copy.cap_id).badge == 0);

    const CPtr read_only_cptr = pack_path({
        CPtrStep{0, 0, 8, 2},
        CPtrStep{0, 0, 8, 3},
    });
    CopyRequest copy_escalation;
    copy_escalation.source_cptr = read_only_cptr;
    copy_escalation.destination_cnode = copies;
    copy_escalation.destination_slot = 4;
    copy_escalation.rights = Rights::Write;
    const DeriveOutcome copy_escalated = system.copy(copy_escalation);
    CHECK(!copy_escalated.ok());
    CHECK(copy_escalated.error == ErrorCode::RightsEscalation);

    CopyRequest duplicate_destination;
    duplicate_destination.source_cptr = endpoint_cptr;
    duplicate_destination.destination_cnode = copies;
    duplicate_destination.destination_slot = 0;
    duplicate_destination.rights = Rights::Read;
    const DeriveOutcome duplicate = system.copy(duplicate_destination);
    CHECK(!duplicate.ok());
    CHECK(duplicate.error == ErrorCode::SlotOccupied);

    CHECK(system.verify_integrity().ok);
}

GSB_TEST(revoke_cascades_and_watermark_can_reset_only_after_all_revoked) {
    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{8, 0, 0});
    const CapId untyped_cap =
        system.install_untyped(root, 0, 0x60000000ULL, 14);
    const UntypedId untyped_id = system.capability(untyped_cap).untyped_id;
    const CPtr untyped_cptr = pack_path({CPtrStep{0, 0, 8, 0}});

    RetypeRequest frames;
    frames.untyped_cptr = untyped_cptr;
    frames.target_type = CapabilityType::Frame;
    frames.count = 2;
    frames.destination_cnode = root;
    frames.first_slot = 1;
    const RetypeOutcome frame_retype = system.retype(frames);
    CHECK(frame_retype.ok());
    CHECK(frame_retype.end_offset == 8192);
    const CapId frame_zero = frame_retype.cap_ids[0];
    const CapId frame_one = frame_retype.cap_ids[1];
    const CPtr frame_zero_cptr = pack_path({CPtrStep{0, 0, 8, 1}});
    const CPtr frame_one_cptr = pack_path({CPtrStep{0, 0, 8, 2}});

    const CNodeId copies = system.create_cnode(CNodeConfig{8, 0, 0});
    CHECK(system.install_cnode(root, 3, copies) != kInvalidId);

    CopyRequest copy_zero_to_slot_zero;
    copy_zero_to_slot_zero.source_cptr = frame_zero_cptr;
    copy_zero_to_slot_zero.destination_cnode = copies;
    copy_zero_to_slot_zero.destination_slot = 0;
    copy_zero_to_slot_zero.rights = Rights::All;
    const DeriveOutcome copy_zero_a = system.copy(copy_zero_to_slot_zero);
    CHECK(copy_zero_a.ok());

    CopyRequest copy_zero_to_slot_one;
    copy_zero_to_slot_one.source_cptr = frame_zero_cptr;
    copy_zero_to_slot_one.destination_cnode = copies;
    copy_zero_to_slot_one.destination_slot = 1;
    copy_zero_to_slot_one.rights = Rights::Read;
    const DeriveOutcome copy_zero_b = system.copy(copy_zero_to_slot_one);
    CHECK(copy_zero_b.ok());

    CopyRequest copy_one;
    copy_one.source_cptr = frame_one_cptr;
    copy_one.destination_cnode = copies;
    copy_one.destination_slot = 2;
    copy_one.rights = Rights::All;
    const DeriveOutcome copy_one_cap = system.copy(copy_one);
    CHECK(copy_one_cap.ok());

    CHECK(system.derivation_descendants(frame_zero).size() == 2);
    CHECK(!system.untyped(untyped_id).all_child_objects_revoked);
    CHECK(system.reset_untyped_watermark(untyped_id) ==
          ErrorCode::WatermarkBusy);
    CHECK(system.untyped(untyped_id).free_index == 8192);

    const RevokeOutcome revoke_leaf =
        system.revoke_capability(copy_zero_a.cap_id);
    CHECK(revoke_leaf.ok());
    CHECK(revoke_leaf.revoked_capabilities.size() == 1);
    CHECK(!system.capability(copy_zero_a.cap_id).alive);
    CHECK(system.cnode(copies).occupied_slots == 2);
    CHECK(system.capability(copy_zero_b.cap_id).alive);
    CHECK(system.reset_untyped_watermark(untyped_id) ==
          ErrorCode::WatermarkBusy);

    const RevokeOutcome revoke_zero = system.revoke(frame_zero_cptr);
    CHECK(revoke_zero.ok());
    CHECK(revoke_zero.revoked_capabilities.size() == 2);
    CHECK(!system.capability(frame_zero).alive);
    CHECK(!system.capability(copy_zero_b.cap_id).alive);
    CHECK(system.cnode(root).slot_count == 256);
    CHECK(system.cnode(root).occupied_slots == 3); // Untyped, frame-one, copies
    CHECK(system.cnode(copies).occupied_slots == 1); // frame-one copy
    CHECK(system.reset_untyped_watermark(untyped_id) ==
          ErrorCode::WatermarkBusy);

    const RevokeOutcome revoke_one = system.revoke(frame_one_cptr);
    CHECK(revoke_one.ok());
    CHECK(revoke_one.revoked_capabilities.size() == 2);
    CHECK(!system.capability(frame_one).alive);
    CHECK(!system.capability(copy_one_cap.cap_id).alive);
    CHECK(system.cnode(root).occupied_slots == 2); // Untyped and copies CNode
    CHECK(system.cnode(copies).occupied_slots == 0);
    CHECK(system.untyped_watermark_reclaimable(untyped_id));
    CHECK(std::find(revoke_one.watermarks_now_reclaimable.begin(),
                    revoke_one.watermarks_now_reclaimable.end(),
                    untyped_id) != revoke_one.watermarks_now_reclaimable.end());

    CHECK(system.reset_untyped_watermark(untyped_id) == ErrorCode::Ok);
    CHECK(system.untyped(untyped_id).free_index == 0);

    RetypeRequest reused;
    reused.untyped_cptr = untyped_cptr;
    reused.target_type = CapabilityType::Frame;
    reused.count = 1;
    reused.destination_cnode = root;
    reused.first_slot = 1;
    const RetypeOutcome reused_out = system.retype(reused);
    CHECK(reused_out.ok());
    CHECK(reused_out.aligned_offset == 0);
    CHECK(reused_out.cap_ids.front() != frame_zero);
    CHECK(system.verify_integrity().ok);
}

GSB_TEST(revoking_untyped_cascades_through_entire_cdt) {
    CapabilitySystem system;
    const CNodeId root = system.create_cnode(CNodeConfig{4, 0, 0});
    system.install_untyped(root, 0, 0x70000000ULL, 12);
    const CPtr untyped_cptr = pack_path({CPtrStep{0, 0, 4, 0}});

    RetypeRequest request;
    request.untyped_cptr = untyped_cptr;
    request.target_type = CapabilityType::Notification;
    request.count = 1;
    request.destination_cnode = root;
    request.first_slot = 1;
    const RetypeOutcome retype = system.retype(request);
    CHECK(retype.ok());

    const CNodeId child_cnode = system.create_cnode(CNodeConfig{4, 0, 0});
    CHECK(system.install_cnode(root, 2, child_cnode) != kInvalidId);
    CopyRequest copy;
    copy.source_cptr = pack_path({CPtrStep{0, 0, 4, 1}});
    copy.destination_cnode = child_cnode;
    copy.destination_slot = 0;
    copy.rights = Rights::Read;
    const DeriveOutcome derived = system.copy(copy);
    CHECK(derived.ok());

    const RevokeOutcome revoke_untyped = system.revoke(untyped_cptr);
    CHECK(revoke_untyped.ok());
    CHECK(revoke_untyped.revoked_capabilities.size() == 3);
    CHECK(!system.capability(retype.cap_ids.front()).alive);
    CHECK(!system.capability(derived.cap_id).alive);
    CHECK(system.cnode(root).occupied_slots == 1); // child CNode remains
    CHECK(system.cnode(child_cnode).occupied_slots == 0);
    const UntypedId untyped_id = retype.untyped_id;
    CHECK(system.untyped_watermark_reclaimable(untyped_id));
    CHECK(system.reset_untyped_watermark(untyped_id) == ErrorCode::Ok);
    CHECK(system.verify_integrity().ok);
}

int main() {
    int failures = 0;
    for (const TestCase& test_case : test_cases()) {
        try {
            test_case.run();
            std::printf("[PASS] %s\n", test_case.name.c_str());
        } catch (const std::exception& error) {
            ++failures;
            std::printf("[FAIL] %s: %s\n", test_case.name.c_str(), error.what());
        } catch (...) {
            ++failures;
            std::printf("[FAIL] %s: unknown exception\n", test_case.name.c_str());
        }
    }

    std::printf("\n%zu test(s), %d failure(s)\n", test_cases().size(), failures);
    return failures == 0 ? 0 : 1;
}

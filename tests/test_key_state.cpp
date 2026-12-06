#include "test_framework.hpp"

#include <array>

#include "gpon/key_manager.hpp"
#include "gpon/ploam.hpp"

using namespace gponsec;

static Key128 fixedKey(uint8_t seed) {
    Key128 key{};
    for (size_t i = 0; i < key.size(); ++i) key[i] = static_cast<uint8_t>(seed + static_cast<uint8_t>(i));
    return key;
}

GPON_TEST(key_slot_zeroizes_raw_key_and_aes_schedule) {
    KeySlot slot;
    const Key128 key = fixedKey(0x10);
    slot.load(key, 7);
    GPON_CHECK_TRUE(slot.valid());
    GPON_CHECK_FALSE(slot.isZeroized());
    GPON_CHECK_TRUE(constantTimeEqual(slot.keyBytes(), key));
    GPON_CHECK_FALSE(slot.cipher().isZeroized());
    GPON_CHECK_EQ(slot.generation(), 7u);

    slot.zeroize();
    GPON_CHECK_FALSE(slot.valid());
    GPON_CHECK_TRUE(slot.isZeroized());
    GPON_CHECK_TRUE(isAllZero(slot.keyBytes().data(), slot.keyBytes().size()));
    GPON_CHECK_TRUE(slot.cipher().isZeroized());
}

GPON_TEST(onu_key_activation_lifecycle_and_duplicate_switch_time) {
    KeyActivationManager manager;
    GPON_CHECK_EQ(manager.phase(), KeyPhase::NoKey);

    const Key128 key = fixedKey(0x20);
    const uint8_t index = manager.onuAcceptGeneratedKey(key);
    GPON_CHECK_EQ(index, 0u); // Key_Index starts at 0 per G.984.3 captures
    GPON_CHECK_EQ(manager.phase(), KeyPhase::ShadowReady);
    GPON_CHECK_TRUE(manager.shadowSlot().valid());
    GPON_CHECK_TRUE(constantTimeEqual(manager.shadowSlot().keyBytes(), key));

    // Switch target equal to current frame is rejected (too late).
    SwitchTimeAcceptance past = manager.onuReceiveSwitchTime(0, 500, 500);
    GPON_CHECK_FALSE(past.status.ok());
    GPON_CHECK_EQ(past.status.code, GponError::SwitchTimeInPast);
    GPON_CHECK_EQ(manager.phase(), KeyPhase::ShadowReady);

    SwitchTimeAcceptance accepted = manager.onuReceiveSwitchTime(0, 1000, 990);
    GPON_CHECK_TRUE(accepted.status.ok());
    GPON_CHECK_FALSE(accepted.duplicate);
    GPON_CHECK_EQ(manager.phase(), KeyPhase::SwitchScheduled);
    GPON_CHECK_EQ(manager.switchTargetSfc(), 1000u);

    // Three redundant copies of the same SwitchTime are idempotent.
    SwitchTimeAcceptance duplicate = manager.onuReceiveSwitchTime(0, 1000, 990);
    GPON_CHECK_TRUE(duplicate.status.ok());
    GPON_CHECK_TRUE(duplicate.duplicate);

    // A conflicting command for the same exchange is refused.
    SwitchTimeAcceptance conflict = manager.onuReceiveSwitchTime(0, 1001, 990);
    GPON_CHECK_EQ(conflict.status.code, GponError::SwitchTimeConflict);
    SwitchTimeAcceptance wrongIndex = manager.onuReceiveSwitchTime(1, 1000, 990);
    GPON_CHECK_EQ(wrongIndex.status.code, GponError::SwitchTimeConflict);

    // Frames before the target keep the old (here: no) active key.
    KeySwitchEvent early = manager.onFrame(999);
    GPON_CHECK_FALSE(early.switched);
    GPON_CHECK_EQ(manager.phase(), KeyPhase::SwitchScheduled);
    GPON_CHECK_FALSE(manager.hasActiveKey());

    // The target frame performs the atomic promotion.
    KeySwitchEvent switched = manager.onFrame(1000);
    GPON_CHECK_TRUE(switched.switched);
    GPON_CHECK_EQ(switched.generation, 1u);
    GPON_CHECK_EQ(switched.keyIndex, 0u);
    GPON_CHECK_EQ(switched.targetSfc, 1000u);
    GPON_CHECK_EQ(manager.phase(), KeyPhase::Active);
    GPON_CHECK_TRUE(manager.hasActiveKey());
    GPON_CHECK_TRUE(constantTimeEqual(manager.activeSlot().keyBytes(), key));
    GPON_CHECK_EQ(manager.activeKeyIndex(), 0u);
    GPON_CHECK_FALSE(manager.shadowSlot().valid());
    GPON_CHECK_EQ(manager.activationCount(), 1u);
    // First promotion wipes the shadow residual copy.
    GPON_CHECK_EQ(manager.zeroizationCount(), 1u);

    // Subsequent frames do not switch again.
    GPON_CHECK_FALSE(manager.onFrame(1001).switched);
    GPON_CHECK_EQ(manager.phase(), KeyPhase::Active);
}

GPON_TEST(olt_fragment_collection_redundancy_and_switch) {
    KeyActivationManager olt;
    GPON_CHECK_TRUE(olt.oltBeginExchange().ok());
    GPON_CHECK_EQ(olt.phase(), KeyPhase::ExchangeOpen);

    const Key128 key = fixedKey(0x30);
    std::array<uint8_t, ploam::KEY_PART_SIZE> first{};
    std::array<uint8_t, ploam::KEY_PART_SIZE> second{};
    ploam::splitKey(key, first, second);

    ploam::KeyFragment fragment0{0, ploam::KEY_FRAGMENT_FIRST, first};
    ploam::KeyFragment fragment1{0, ploam::KEY_FRAGMENT_SECOND, second};

    GPON_CHECK_TRUE(olt.oltCollectFragment(fragment0).ok());
    GPON_CHECK_FALSE(olt.collector().complete());
    // Redundant identical copies are accepted and counted.
    GPON_CHECK_TRUE(olt.oltCollectFragment(fragment0).ok());
    GPON_CHECK_TRUE(olt.oltCollectFragment(fragment0).ok());
    GPON_CHECK_EQ(olt.collector().copyCount(ploam::KEY_FRAGMENT_FIRST), 3u);

    GPON_CHECK_TRUE(olt.oltCollectFragment(fragment1).ok());
    GPON_CHECK_TRUE(olt.oltShadowReady());
    GPON_CHECK_EQ(olt.phase(), KeyPhase::ShadowReady);
    GPON_CHECK_TRUE(constantTimeEqual(olt.shadowSlot().keyBytes(), key));

    // A disagreeing redundant copy is a conflict and must not corrupt the key.
    ploam::KeyFragment bad = fragment0;
    bad.piece[3] = static_cast<uint8_t>(bad.piece[3] ^ 0x01);
    const Status conflict = olt.oltCollectFragment(bad);
    GPON_CHECK_FALSE(conflict.ok());
    GPON_CHECK_EQ(conflict.code, GponError::FragmentConflict);
    GPON_CHECK_TRUE(constantTimeEqual(olt.shadowSlot().keyBytes(), key));

    GPON_CHECK_TRUE(olt.oltScheduleSwitch(0, 2000, 2010).ok());
    GPON_CHECK_EQ(olt.phase(), KeyPhase::SwitchScheduled);
    GPON_CHECK_EQ(olt.switchTargetSfc(), 2010u);

    const KeySwitchEvent event = olt.onFrame(2010);
    GPON_CHECK_TRUE(event.switched);
    GPON_CHECK_TRUE(constantTimeEqual(olt.activeSlot().keyBytes(), key));
    GPON_CHECK_EQ(olt.zeroizationCount(), 1u);
}

GPON_TEST(second_switch_zeroizes_expired_active_material) {
    KeyActivationManager manager;
    const Key128 key1 = fixedKey(0x11);
    const Key128 key2 = fixedKey(0x22);

    manager.onuAcceptGeneratedKey(key1);
    GPON_CHECK_TRUE(manager.onuReceiveSwitchTime(0, 10, 0).status.ok());
    GPON_CHECK_TRUE(manager.onFrame(10).switched);
    GPON_CHECK_TRUE(constantTimeEqual(manager.activeSlot().keyBytes(), key1));
    const uint64_t countAfterFirst = manager.zeroizationCount();
    GPON_CHECK_EQ(countAfterFirst, 1u);

    // Second rekey cycle: new ONU-generated key gets index 1.
    const uint8_t secondIndex = manager.onuAcceptGeneratedKey(key2);
    GPON_CHECK_EQ(secondIndex, 1u);
    GPON_CHECK_TRUE(manager.onuReceiveSwitchTime(1, 20, 10).status.ok());

    const KeySwitchEvent event = manager.onFrame(20);
    GPON_CHECK_TRUE(event.switched);
    GPON_CHECK_EQ(event.generation, 2u);
    GPON_CHECK_EQ(event.keyIndex, 1u);
    GPON_CHECK_TRUE(constantTimeEqual(manager.activeSlot().keyBytes(), key2));

    // One zeroization for the expired K1 active slot and one for the K2
    // shadow residual.
    GPON_CHECK_EQ(manager.zeroizationCount(), countAfterFirst + 2u);
    GPON_CHECK_EQ(manager.activationCount(), 2u);
    GPON_CHECK_FALSE(manager.shadowSlot().valid());
}

GPON_TEST(switch_target_accepts_wrap_around_30bit_boundary) {
    KeyActivationManager manager;
    manager.onuAcceptGeneratedKey(fixedKey(0x55));
    const uint32_t current = GPON_SFC_MOD - 5;
    const uint32_t target = 3; // wraps: distance 8 frames
    SwitchTimeAcceptance acceptance =
        manager.onuReceiveSwitchTime(0, target, current);
    GPON_CHECK_TRUE(acceptance.status.ok());
    GPON_CHECK_EQ(manager.switchTargetSfc(), target);

    GPON_CHECK_FALSE(manager.onFrame(GPON_SFC_MOD - 1).switched);
    GPON_CHECK_FALSE(manager.onFrame(0).switched);
    GPON_CHECK_TRUE(manager.onFrame(3).switched);
}

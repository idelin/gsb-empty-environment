#include "test_framework.hpp"

#include "mioty/session.hpp"
#include "mioty/replay_window.hpp"

using namespace mioty;

MIOTY_TEST_CASE(session_fsm_happy_path_and_re_attach) {
    SessionFsm fsm;
    MIOTY_CHECK(fsm.state() == SessionState::Unattached);

    MIOTY_CHECK(fsm.confirmAttach() == Error::IllegalStateTransition);
    MIOTY_CHECK(fsm.detach() == Error::IllegalStateTransition);

    MIOTY_CHECK(fsm.requestAttach() == Error::Ok);
    MIOTY_CHECK(fsm.state() == SessionState::AttachRequest);
    MIOTY_CHECK(fsm.requestAttach() == Error::IllegalStateTransition);

    MIOTY_CHECK(fsm.confirmAttach() == Error::Ok);
    MIOTY_CHECK(fsm.state() == SessionState::Attached);
    MIOTY_CHECK(fsm.confirmAttach() == Error::IllegalStateTransition);

    MIOTY_CHECK(fsm.detach() == Error::Ok);
    MIOTY_CHECK(fsm.state() == SessionState::Detached);

    // Re-attach from DETACHED is the legal recovery edge.
    MIOTY_CHECK(fsm.requestAttach() == Error::Ok);
    MIOTY_CHECK(fsm.state() == SessionState::AttachRequest);
    MIOTY_CHECK(fsm.confirmAttach() == Error::Ok);
    MIOTY_CHECK(fsm.state() == SessionState::Attached);
}

MIOTY_TEST_CASE(session_fsm_reject_and_force_reattach) {
    SessionFsm fsm;
    fsm.requestAttach();
    MIOTY_CHECK(fsm.rejectAttach() == Error::Ok);
    MIOTY_CHECK(fsm.state() == SessionState::Detached);
    MIOTY_CHECK(!fsm.reattachRequired());

    fsm.requestAttach();
    fsm.confirmAttach();
    MIOTY_CHECK(fsm.forceReattach() == Error::Ok);
    MIOTY_CHECK(fsm.state() == SessionState::Detached);
    MIOTY_CHECK(fsm.reattachRequired());

    fsm.reset();
    MIOTY_CHECK(fsm.state() == SessionState::Unattached);
    MIOTY_CHECK(!fsm.reattachRequired());
}

MIOTY_TEST_CASE(session_address_registry_mapping) {
    AddressRegistry registry;
    const Eui64 eui1 = euiFromHex("0200000000000001");
    const Eui64 eui2 = euiFromHex("0200000000000002");

    MIOTY_CHECK(registry.addMapping(eui1, 0x1234) == Error::Ok);
    MIOTY_CHECK(registry.addMapping(eui2, 0x5678) == Error::Ok);

    // Same mapping re-added is idempotent.
    MIOTY_CHECK(registry.addMapping(eui1, 0x1234) == Error::Ok);
    // Conflicting EUI->short.
    MIOTY_CHECK(registry.addMapping(eui1, 0x9999) == Error::AddressMappingMismatch);
    // Conflicting short->EUI.
    MIOTY_CHECK(registry.addMapping(eui2, 0x1234) == Error::AddressMappingMismatch);

    std::uint16_t shortOut = 0;
    MIOTY_CHECK(registry.lookupShort(eui1, shortOut));
    MIOTY_CHECK_EQ(shortOut, 0x1234);
    Eui64 euiOut{};
    MIOTY_CHECK(registry.lookupEui(0x5678, euiOut));
    MIOTY_CHECK(euiOut == eui2);

    MIOTY_CHECK(registry.verifyMapping(eui1, 0x1234) == Error::Ok);
    MIOTY_CHECK(registry.verifyMapping(eui1, 0x1235) == Error::AddressMappingMismatch);
    MIOTY_CHECK(registry.verifyMapping(euiFromHex("0200000000000009"), 1) ==
               Error::UnknownEui);

    registry.removeEui(eui1);
    MIOTY_CHECK(!registry.lookupShort(eui1, shortOut));
    MIOTY_CHECK(!registry.lookupEui(0x1234, euiOut));
    MIOTY_CHECK_EQ(registry.size(), 1u);
}

MIOTY_TEST_CASE(session_replay_window_in_order_and_replay) {
    ReplayWindow window;
    MIOTY_CHECK(!window.initialized());
    MIOTY_CHECK(window.peek(0) == ReplayWindow::Decision::Accept);
    window.commit(0);
    MIOTY_CHECK(window.initialized());
    MIOTY_CHECK_EQ(window.maxCounter(), 0u);

    MIOTY_CHECK(window.peek(0) == ReplayWindow::Decision::Replay);
    MIOTY_CHECK(window.peek(1) == ReplayWindow::Decision::Accept);
    window.commit(1);
    MIOTY_CHECK(window.peek(1) == ReplayWindow::Decision::Replay);

    // Out-of-order within the window is accepted once.
    MIOTY_CHECK(window.peek(5) == ReplayWindow::Decision::Accept);
    window.commit(5);
    MIOTY_CHECK(window.peek(3) == ReplayWindow::Decision::Accept);
    window.commit(3);
    MIOTY_CHECK(window.peek(3) == ReplayWindow::Decision::Replay);
    MIOTY_CHECK(window.contains(3));
    MIOTY_CHECK(!window.contains(4));
}

MIOTY_TEST_CASE(session_replay_window_old_counters_fall_out) {
    ReplayWindow window;
    window.commit(100);
    // Offset 63 is still inside the 64-bit window.
    MIOTY_CHECK(window.peek(100 - 63) == ReplayWindow::Decision::Accept);
    window.commit(100 - 63);
    // Offset 64 is too old.
    MIOTY_CHECK(window.peek(100 - 64) == ReplayWindow::Decision::TooOld);

    // Advancing by a large delta flushes the bitmap.
    window.commit(100000);
    MIOTY_CHECK(window.peek(100) == ReplayWindow::Decision::TooOld);
    MIOTY_CHECK(window.peek(99999) == ReplayWindow::Decision::Accept);
    window.commit(99999);
    MIOTY_CHECK(window.peek(99999) == ReplayWindow::Decision::Replay);
}

MIOTY_TEST_CASE(session_replay_window_exhausted_sentinel) {
    ReplayWindow window;
    window.commit(0xFFFFFFF0u);
    MIOTY_CHECK(window.peek(0xFFFFFFFFu) == ReplayWindow::Decision::Exhausted);
    MIOTY_CHECK(window.peek(0xFFFFFFFEu) == ReplayWindow::Decision::Accept);
    window.commit(0xFFFFFFFEu);
    MIOTY_CHECK(window.peek(0xFFFFFFFEu) == ReplayWindow::Decision::Replay);
    MIOTY_CHECK(window.peek(0xFFFFFF00u) == ReplayWindow::Decision::TooOld);
}

MIOTY_TEST_CASE(session_counter_allocator_never_wraps) {
    CounterAllocator allocator(0xFFFFFFFEu);
    std::uint32_t counter = 0;
    MIOTY_CHECK(allocator.allocate(counter) == Error::Ok);
    MIOTY_CHECK_EQ(counter, 0xFFFFFFFEu);
    MIOTY_CHECK_EQ(allocator.next(), 0xFFFFFFFFu);

    // The 0xFFFFFFFF value is never emitted and the allocator never wraps to 0.
    MIOTY_CHECK(allocator.allocate(counter) == Error::CounterExhausted);
    MIOTY_CHECK_EQ(counter, 0xFFFFFFFEu); // output untouched on failure
    MIOTY_CHECK(allocator.allocate(counter) == Error::CounterExhausted);
    MIOTY_CHECK_EQ(allocator.next(), 0xFFFFFFFFu);

    allocator.reset(0);
    MIOTY_CHECK(allocator.allocate(counter) == Error::Ok);
    MIOTY_CHECK_EQ(counter, 0u);
}

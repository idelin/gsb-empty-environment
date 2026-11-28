#include "virtio/packed_virtqueue.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace vp = virtio::packed;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__     \
                      << ": " #condition << '\n';                              \
            std::exit(1);                                                      \
        }                                                                      \
    } while (false)

namespace {

template <typename T, std::size_t N>
std::uint64_t address_of(std::array<T, N>& value) {
    return reinterpret_cast<std::uint64_t>(value.data());
}

void test_layout_and_flag_encoding() {
    static_assert(sizeof(vp::virtq_desc) == 16);
    static_assert(alignof(vp::virtq_desc) == 16);
    static_assert(offsetof(vp::virtq_desc, addr) == 0);
    static_assert(offsetof(vp::virtq_desc, len) == 8);
    static_assert(offsetof(vp::virtq_desc, id) == 12);
    static_assert(offsetof(vp::virtq_desc, flags) == 14);
    static_assert(sizeof(vp::virtq_event_suppress) == 4);

    const vp::virtq_desc descriptor{
        std::uint64_t{0x1122334455667788},
        std::uint32_t{0xaabbccdd},
        std::uint16_t{0x1234},
        std::uint16_t{0x8001}};
    std::array<std::uint8_t, 16> bytes{};
    std::memcpy(bytes.data(), &descriptor, sizeof(descriptor));
    const std::array<std::uint8_t, 16> expected{
        0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,
        0xdd, 0xcc, 0xbb, 0xaa, 0x34, 0x12, 0x01, 0x80};
    CHECK(bytes == expected);

    CHECK((vp::kDescFAvailBit == 0x0080u));
    CHECK((vp::kDescFUsedBit == 0x8000u));
    CHECK(vp::descriptor_is_available(0x0080u, true));
    CHECK(!vp::descriptor_is_used(0x0080u, true));
    CHECK(vp::descriptor_is_used(0x8080u, true));
    CHECK(vp::descriptor_is_available(0x8000u, false));
    CHECK(vp::descriptor_is_used(0x0000u, false));

    vp::virtq_event_suppress event{};
    event.set_desc(13, true);
    CHECK(event.desc_event_flags == vp::kRingEventDesc);
    CHECK(event.offset() == 13);
    CHECK(event.wrap());
    event.set_disable();
    CHECK(event.action() == vp::kRingEventDisable);
}

void test_non_power_of_two_many_wraps() {
    vp::PackedVirtqueue queue(7);
    std::array<std::uint8_t, 8> payload{};
    std::uint16_t expected_head = 0;
    bool expected_wrap = true;

    for (std::uint16_t id = 0; id < 43; ++id) {
        const vp::SubmitResult submit =
            queue.driver().submit(id, {{address_of(payload), 8, true}});
        CHECK(submit);
        CHECK(submit.head_index == expected_head);
        CHECK(submit.head_wrap == expected_wrap);
        CHECK(queue.driver().in_flight_slots() == 1);

        const vp::VirtqDesc& head =
            queue.ring().descriptors()[submit.head_index];
        CHECK(head.id == id);
        CHECK(vp::descriptor_is_available(head.flags, expected_wrap));
        CHECK(!vp::descriptor_is_used(head.flags, expected_wrap));

        const auto popped = queue.device().pop();
        CHECK(popped.has_value());
        CHECK(popped->id == id);
        CHECK(popped->head_wrap == expected_wrap);
        CHECK(popped->ring_slots == 1);

        const vp::CompleteResult completed =
            queue.device().complete(id, 8);
        CHECK(completed);
        CHECK(completed.interrupt);
        CHECK(vp::descriptor_is_used(head.flags, expected_wrap));

        const auto completion = queue.driver().poll_used();
        CHECK(completion.has_value());
        CHECK(completion->id == id);
        CHECK(completion->written_len == 8);
        CHECK(completion->head_index == submit.head_index);
        CHECK(completion->ring_slots == 1);
        CHECK(queue.driver().in_flight_slots() == 0);

        expected_head = static_cast<std::uint16_t>((expected_head + 1u) % 7u);
        if (expected_head == 0) {
            expected_wrap = !expected_wrap;
        }
    }
}

void test_chain_and_out_of_order_reclaim() {
    vp::PackedVirtqueue queue(7);
    std::array<std::uint8_t, 16> a0{};
    std::array<std::uint8_t, 16> a1{};
    std::array<std::uint8_t, 16> a2{};
    std::array<std::uint8_t, 16> b0{};
    std::array<std::uint8_t, 16> b1{};
    std::array<std::uint8_t, 16> c0{};

    const auto a = queue.driver().submit(
        10, {{address_of(a0), 16, false},
             {address_of(a1), 16, false},
             {address_of(a2), 16, true}});
    const auto b = queue.driver().submit(
        11, {{address_of(b0), 16, false}, {address_of(b1), 16, true}});
    const auto c = queue.driver().submit(
        12, {{address_of(c0), 16, true}});
    CHECK(a && b && c);
    CHECK(a.head_index == 0 && a.ring_slots == 3);
    CHECK(b.head_index == 3 && b.ring_slots == 2);
    CHECK(c.head_index == 5 && c.ring_slots == 1);
    CHECK(queue.driver().in_flight_slots() == 6);

    const vp::VirtqDesc* ring = queue.ring().descriptors();
    CHECK((ring[0].flags & vp::kDescFNext) != 0);
    CHECK((ring[1].flags & vp::kDescFNext) != 0);
    CHECK((ring[2].flags & vp::kDescFNext) == 0);
    CHECK((ring[0].flags & vp::kDescFWrite) == 0);
    CHECK((ring[2].flags & vp::kDescFWrite) != 0);

    auto device_a = queue.device().pop();
    auto device_b = queue.device().pop();
    auto device_c = queue.device().pop();
    CHECK(device_a && device_b && device_c);
    CHECK(device_a->ring_slots == 3);
    CHECK(device_b->ring_slots == 2);
    CHECK(device_c->ring_slots == 1);
    CHECK(device_a->readable_bytes == 32);
    CHECK(device_a->writable_bytes == 16);

    // Complete the last request first.  The driver must reclaim exactly that
    // request, with its id, buffers, and three-slot span still intact.
    CHECK(queue.device().complete(12, 16));
    auto completion_c = queue.driver().poll_used();
    CHECK(completion_c.has_value());
    CHECK(completion_c->id == 12);
    CHECK(completion_c->head_index == 5);
    CHECK(completion_c->ring_slots == 1);
    CHECK(completion_c->buffers.size() == 1);
    CHECK(completion_c->buffers[0].addr == address_of(c0));
    CHECK(queue.driver().in_flight_slots() == 5);
    CHECK(!queue.driver().poll_used().has_value());

    CHECK(queue.device().complete(11, 16));
    auto completion_b = queue.driver().poll_used();
    CHECK(completion_b.has_value());
    CHECK(completion_b->id == 11);
    CHECK(completion_b->ring_slots == 2);
    CHECK(completion_b->written_len == 16);
    CHECK(queue.driver().in_flight_slots() == 3);
    CHECK(!queue.driver().poll_used().has_value());

    // Complete A out of order as well.  The completion must return every
    // associated buffer and all three descriptor slots.
    CHECK(queue.device().complete(10, 16));
    auto completion_a = queue.driver().poll_used();
    CHECK(completion_a.has_value());
    CHECK(completion_a->id == 10);
    CHECK(completion_a->ring_slots == 3);
    CHECK(completion_a->buffers.size() == 3);
    CHECK(completion_a->buffers[0].addr == address_of(a0));
    CHECK(completion_a->buffers[1].addr == address_of(a1));
    CHECK(completion_a->buffers[2].addr == address_of(a2));
    CHECK(completion_a->buffers[2].writable);
    CHECK(queue.driver().in_flight_slots() == 0);

    // With every slot free, exercise a chain that starts at index 6 and wraps
    // through indices 0 and 1.  AVAIL/USED state changes across the wrap.
    std::array<std::uint8_t, 8> d0{};
    std::array<std::uint8_t, 8> d1{};
    std::array<std::uint8_t, 8> d2{};
    const auto d = queue.driver().submit(
        13, {{address_of(d0), 8, true},
             {address_of(d1), 8, true},
             {address_of(d2), 8, true}});
    CHECK(d);
    CHECK(d.head_index == 6);
    CHECK(d.ring_slots == 3);
    CHECK(queue.driver().driver_wrap_counter() == false);
    CHECK(queue.driver().next_avail_index() == 2);
    CHECK(vp::descriptor_is_available(ring[6].flags, true));
    CHECK(vp::descriptor_is_available(ring[0].flags, false));
    CHECK(vp::descriptor_is_available(ring[1].flags, false));

    auto device_d = queue.device().pop();
    CHECK(device_d.has_value());
    CHECK(device_d->ring_slots == 3);
    CHECK(device_d->buffers.size() == 3);
    CHECK(queue.device().device_wrap_counter() == false);
    CHECK(queue.device().next_avail_index() == 2);
    CHECK(queue.device().complete_at(6, 24));
    auto completion_d = queue.driver().poll_used();
    CHECK(completion_d.has_value());
    CHECK(completion_d->id == 13);
    CHECK(completion_d->written_len == 24);
    CHECK(completion_d->ring_slots == 3);
}

void test_queue_size_13_chains_and_reuse() {
    vp::PackedVirtqueue queue(13);
    std::array<std::array<std::uint8_t, 8>, 13> storage{};

    for (std::uint16_t round = 0; round < 9; ++round) {
        const std::uint16_t id_a =
            static_cast<std::uint16_t>(round * 2u + 1u);
        const std::uint16_t id_b =
            static_cast<std::uint16_t>(round * 2u + 2u);
        const std::uint32_t a_head = queue.driver().next_avail_index();
        const bool a_wrap = queue.driver().driver_wrap_counter();

        const auto a = queue.driver().submit(
            id_a, {{address_of(storage[0]), 8, true},
                   {address_of(storage[1]), 8, true}});
        const auto b = queue.driver().submit(
            id_b, {{address_of(storage[2]), 8, true},
                   {address_of(storage[3]), 8, true},
                   {address_of(storage[4]), 8, true}});
        CHECK(a && b);
        CHECK(a.head_index == a_head);
        CHECK(a.ring_slots == 2);
        CHECK(b.ring_slots == 3);

        auto popped_a = queue.device().pop();
        auto popped_b = queue.device().pop();
        CHECK(popped_a && popped_b);
        CHECK(popped_a->head_wrap == a_wrap);

        // Reverse order every other round.
        if ((round % 2u) == 0) {
            CHECK(queue.device().complete(id_b, 24));
            CHECK(queue.device().complete(id_a, 16));
        } else {
            CHECK(queue.device().complete(id_a, 16));
            CHECK(queue.device().complete(id_b, 24));
        }
        const auto completions = queue.driver().poll_used_all();
        CHECK(completions.size() == 2);
        CHECK(completions[0].id == id_a);
        CHECK(completions[1].id == id_b);
        CHECK(queue.driver().in_flight_slots() == 0);
    }
}

void test_indirect_end_to_end() {
    vp::DriverConfig config;
    config.indirect_threshold = 2;
    vp::PackedVirtqueue queue(7, config);
    std::array<char, 5> hello{{'h', 'e', 'l', 'l', 'o'}};
    std::array<char, 5> world{{'w', 'o', 'r', 'l', 'd'}};
    std::array<char, 8> response{};
    std::array<char, 4> tail{};

    const auto submit = queue.driver().submit(
        77, {{address_of(hello), 5, false},
             {address_of(world), 5, false},
             {address_of(response), 8, true},
             {address_of(tail), 4, true}});
    CHECK(submit);
    CHECK(submit.indirect);
    CHECK(submit.ring_slots == 1);
    CHECK(submit.head_index == 0);

    const vp::VirtqDesc& head = queue.ring().descriptors()[0];
    CHECK((head.flags & vp::kDescFIndirect) != 0);
    CHECK((head.flags & vp::kDescFNext) == 0);
    CHECK(head.len == 4u * 16u);
    const auto* table = reinterpret_cast<const vp::VirtqDesc*>(head.addr);
    CHECK(table[0].len == 5);
    CHECK(table[1].len == 5);
    CHECK((table[0].flags & vp::kDescFNext) != 0);
    CHECK((table[2].flags & vp::kDescFWrite) != 0);
    CHECK((table[3].flags & vp::kDescFNext) == 0);

    auto request = queue.device().pop();
    CHECK(request.has_value());
    CHECK(request->indirect);
    CHECK(request->ring_slots == 1);
    CHECK(request->buffers.size() == 4);
    CHECK(request->readable_bytes == 10);
    CHECK(request->writable_bytes == 12);
    CHECK(request->indirect_addr == head.addr);
    CHECK(request->indirect_len == 4u * 16u);

    std::array<char, 10> received{};
    CHECK(request->read(0, received.data(), received.size()) == 10);
    CHECK(std::memcmp(received.data(), "helloworld", 10) == 0);
    std::array<char, 6> body{{'a', 'n', 's', 'w', 'e', 'r'}};
    CHECK(request->write(0, body.data(), body.size()) == 6);
    CHECK(std::memcmp(response.data(), "answer", 6) == 0);
    CHECK(request->write(6, "OK", 2) == 2);
    CHECK(response[6] == 'O' && response[7] == 'K');

    CHECK(queue.device().complete(77, 8));
    auto completion = queue.driver().poll_used();
    CHECK(completion.has_value());
    CHECK(completion->id == 77);
    CHECK(completion->indirect);
    CHECK(completion->ring_slots == 1);
    CHECK(completion->written_len == 8);
    CHECK(completion->buffers.size() == 4);
    CHECK(queue.driver().in_flight_slots() == 0);
}

void test_indirect_when_linear_does_not_fit() {
    vp::DriverConfig config;
    config.indirect_threshold = 100;
    vp::PackedVirtqueue queue(7, config);
    std::array<std::array<std::uint8_t, 4>, 8> storage{};

    const auto first = queue.driver().submit(
        1, {{address_of(storage[0]), 4, false},
            {address_of(storage[1]), 4, false},
            {address_of(storage[2]), 4, false},
            {address_of(storage[3]), 4, false}});
    CHECK(first);
    CHECK(!first.indirect);
    CHECK(first.ring_slots == 4);

    // The linear cursor is at 4 with only slots 4, 5, and 6 free.  Four
    // entries cannot form a linear chain, so the driver must fall back to a
    // one-slot indirect request.
    const auto second = queue.driver().submit(
        2, {{address_of(storage[4]), 4, false},
            {address_of(storage[5]), 4, false},
            {address_of(storage[6]), 4, false},
            {address_of(storage[7]), 4, false}});
    CHECK(second);
    CHECK(second.indirect);
    CHECK(second.ring_slots == 1);
    CHECK(second.head_index == 4);
    CHECK(queue.driver().in_flight_slots() == 5);

    auto request_first = queue.device().pop();
    auto request_second = queue.device().pop();
    CHECK(request_first && request_second);
    CHECK(request_first->ring_slots == 4);
    CHECK(request_second->indirect);
    CHECK(request_second->ring_slots == 1);
    CHECK(request_second->buffers.size() == 4);

    CHECK(queue.device().complete(2, 0));
    CHECK(queue.device().complete(1, 0));
    const auto completions = queue.driver().poll_used_all();
    CHECK(completions.size() == 2);
    CHECK(completions[0].id == 1);
    CHECK(completions[1].id == 2);
    CHECK(completions[1].indirect);
    CHECK(queue.driver().available_slots() == 7);
}

void test_event_suppression() {
    using vp::RingPosition;
    vp::virtq_event_suppress event{};

    event.set_enable();
    CHECK(vp::event_should_fire(event, 7, {2, true}, {3, true}));
    event.set_disable();
    CHECK(!vp::event_should_fire(event, 7, {2, true}, {5, false}));

    event.set_desc(3, true);
    CHECK(!vp::event_should_fire(event, 7, {1, true}, {2, true}));
    CHECK(vp::event_should_fire(event, 7, {1, true}, {4, true}));
    CHECK(!vp::event_should_fire(event, 7, {1, true}, {3, true}));
    CHECK(vp::event_should_fire(event, 7, {3, true}, {4, true}));
    CHECK(!vp::event_should_fire(event, 7, {4, true}, {6, true}));

    // Crossing the end of a 7-entry ring flips the wrap counter.  A target at
    // index 6 in the old wrap is reachable; a target at the new cursor is not
    // fired until the next descriptor is consumed.
    event.set_desc(6, true);
    CHECK(vp::event_should_fire(event, 7, {5, true}, {2, false}));
    event.set_desc(0, false);
    CHECK(vp::event_should_fire(event, 7, {5, true}, {2, false}));
    event.set_desc(2, false);
    CHECK(!vp::event_should_fire(event, 7, {5, true}, {2, false}));
    event.set_desc(4, true);
    CHECK(!vp::event_should_fire(event, 7, {5, true}, {2, false}));
    CHECK(vp::event_position_matches(event, RingPosition{4, true}));

    vp::PackedVirtqueue queue(7);
    std::array<std::uint8_t, 8> payload{};

    // Interrupt precisely after descriptor zero is used.
    queue.driver().set_interrupt_event(0, true);
    CHECK(queue.driver().submit(1, {{address_of(payload), 8, true}}));
    CHECK(queue.device().pop().has_value());
    const auto first = queue.device().complete(1, 8);
    CHECK(first);
    CHECK(first.interrupt);

    queue.driver().disable_interrupts();
    CHECK(queue.driver().submit(2, {{address_of(payload), 8, true}}));
    CHECK(queue.device().pop().has_value());
    const auto second = queue.device().complete(2, 8);
    CHECK(second);
    CHECK(!second.interrupt);

    queue.driver().set_interrupt_event(2, true);
    CHECK(queue.driver().submit(3, {{address_of(payload), 8, true}}));
    CHECK(queue.device().pop().has_value());
    const auto third = queue.device().complete(3, 8);
    CHECK(third);
    CHECK(third.interrupt);
    const auto earlier = queue.driver().poll_used_all();
    CHECK(earlier.size() == 3);
    CHECK(earlier[0].id == 1);
    CHECK(earlier[2].id == 3);

    // The device controls kick suppression through the driver event.
    queue.device().set_notification_event(3, true);
    const auto kicked = queue.driver().submit(
        4, {{address_of(payload), 8, true}});
    CHECK(kicked);
    CHECK(kicked.kick);

    queue.device().disable_notifications();
    const auto not_kicked = queue.driver().submit(
        5, {{address_of(payload), 8, true}});
    CHECK(not_kicked);
    CHECK(!not_kicked.kick);

    queue.device().set_notification_event(5, true);
    const auto kicked_again = queue.driver().submit(
        6, {{address_of(payload), 8, true}});
    CHECK(kicked_again);
    CHECK(kicked_again.kick);

    // No further event target has been reached yet.
    queue.device().set_notification_event(9, true);
    const auto no_event = queue.driver().submit(
        7, {{address_of(payload), 8, true}});
    CHECK(no_event);
    CHECK(!no_event.kick);

    CHECK(queue.driver().poll_used().has_value() == false);
    for (std::uint16_t id = 4; id <= 7; ++id) {
        CHECK(queue.device().pop().has_value());
        CHECK(queue.device().complete(id, 8));
    }
    CHECK(queue.driver().poll_used_all().size() == 4);
}

void test_full_ring_span_and_event() {
    vp::PackedVirtqueue queue(7);
    std::array<std::array<std::uint8_t, 1>, 7> storage{};
    std::vector<vp::SgBuffer> buffers;
    for (auto& byte : storage) {
        buffers.push_back(vp::SgBuffer{address_of(byte), 1, true});
    }

    // A target at the old cursor is still consumed when the request spans the
    // entire ring, even though old_position == new_position after one lap.
    queue.driver().set_interrupt_event(0, true);
    queue.device().set_notification_event(0, true);
    const auto submit = queue.driver().submit(1, buffers);
    CHECK(submit);
    CHECK(submit.kick);
    CHECK(submit.ring_slots == 7);
    CHECK(queue.driver().next_avail_index() == 0);
    CHECK(queue.driver().driver_wrap_counter() == false);

    auto request = queue.device().pop();
    CHECK(request.has_value());
    CHECK(request->ring_slots == 7);
    CHECK(queue.device().next_avail_index() == 0);
    CHECK(queue.device().device_wrap_counter() == false);
    const auto completed = queue.device().complete(1, 7);
    CHECK(completed);
    CHECK(completed.interrupt);
    CHECK(queue.device().next_used_index() == 0);
    CHECK(queue.device().used_wrap_counter() == false);

    auto completion = queue.driver().poll_used();
    CHECK(completion.has_value());
    CHECK(completion->id == 1);
    CHECK(completion->ring_slots == 7);
    CHECK(completion->written_len == 7);
    CHECK(queue.driver().available_slots() == 7);
}

void test_out_of_order_desc_interrupt() {
    vp::PackedVirtqueue queue(7);
    std::array<std::uint8_t, 1> payload{};

    for (std::uint16_t id = 1; id <= 6; ++id) {
        CHECK(queue.driver().submit(
            id, {{address_of(payload), 1, true}}));
    }
    for (std::uint16_t id = 1; id <= 6; ++id) {
        CHECK(queue.device().pop().has_value());
    }

    // Request 6 is at descriptor 5.  It completes before requests 1..5, so
    // its exact descriptor span must be used for the DESC interrupt check.
    queue.driver().set_interrupt_event(5, true);
    const auto completed_six = queue.device().complete(6, 1);
    CHECK(completed_six);
    CHECK(completed_six.interrupt);
    auto completion_six = queue.driver().poll_used();
    CHECK(completion_six.has_value());
    CHECK(completion_six->id == 6);

    // The target at 4 is outside request 5's one-slot span until request 5
    // itself is completed.
    queue.driver().set_interrupt_event(4, true);
    const auto completed_five = queue.device().complete(5, 1);
    CHECK(completed_five);
    CHECK(completed_five.interrupt);
    auto completion_five = queue.driver().poll_used();
    CHECK(completion_five.has_value());
    CHECK(completion_five->id == 5);

    // Descriptor 5 is behind the now-advanced completion cursor; completing
    // an unrelated lower descriptor must not re-fire that old target.
    queue.driver().set_interrupt_event(5, true);
    const auto completed_one = queue.device().complete(1, 1);
    CHECK(completed_one);
    CHECK(!completed_one.interrupt);
}

void test_errors_and_external_view() {
    vp::PackedVirtqueue queue(7);
    std::array<std::uint8_t, 4> payload{};
    const vp::SgBuffer buffer{address_of(payload), 4, true};

    CHECK(queue.driver().submit(1, {buffer}));
    const auto duplicate = queue.driver().submit(1, {buffer});
    CHECK(!duplicate);
    CHECK(duplicate.status == vp::SubmitStatus::DuplicateId);

    CHECK(queue.driver().submit(2, {buffer, buffer, buffer, buffer, buffer,
                                    buffer, buffer}));
    CHECK(queue.driver().submit(3, {buffer}));

    vp::DriverConfig no_indirect;
    no_indirect.indirect_enabled = false;
    vp::PackedVirtqueue full_queue(7, no_indirect);
    CHECK(full_queue.driver().submit(
        1, {buffer, buffer, buffer, buffer, buffer, buffer, buffer}));
    const auto full = full_queue.driver().submit(2, {buffer});
    CHECK(!full);
    CHECK(full.status == vp::SubmitStatus::NoSpace);

    CHECK(queue.device().pop().has_value());
    CHECK(queue.device().pop().has_value());
    CHECK(queue.device().complete(2, 0));
    CHECK(queue.driver().poll_used().has_value());

    alignas(16) std::array<vp::VirtqDesc, 5> descriptors{};
    vp::VirtqEventSuppress driver_event{};
    vp::VirtqEventSuppress device_event{};
    driver_event.set_enable();
    device_event.set_enable();
    const vp::PackedRingView view{
        5, descriptors.data(), &driver_event, &device_event};
    vp::PackedDriver driver(view);
    vp::PackedDevice device(view);
    CHECK(driver.submit(9, {{address_of(payload), 4, true}}));
    auto request = device.pop();
    CHECK(request.has_value());
    CHECK(request->id == 9);
    CHECK(device.complete(9, 4));
    auto completion = driver.poll_used();
    CHECK(completion.has_value());
    CHECK(completion->id == 9);
}

}  // namespace

int main() {
    test_layout_and_flag_encoding();
    test_non_power_of_two_many_wraps();
    test_chain_and_out_of_order_reclaim();
    test_queue_size_13_chains_and_reuse();
    test_indirect_end_to_end();
    test_indirect_when_linear_does_not_fit();
    test_event_suppression();
    test_full_ring_span_and_event();
    test_out_of_order_desc_interrupt();
    test_errors_and_external_view();
    std::cout << "packed virtqueue tests passed\n";
    return 0;
}

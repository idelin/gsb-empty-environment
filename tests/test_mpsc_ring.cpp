#include "gsb/mpsc_ring.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <unordered_map>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void report_failure(const char* file, int line, const char* expression) {
  ++g_failures;
  std::fprintf(stderr, "  CHECK failed %s:%d: %s\n", file, line, expression);
}

#define CHECK(cond)                                                                    \
  do {                                                                                 \
    ++g_checks;                                                                        \
    if (!(cond)) {                                                                     \
      ::report_failure(__FILE__, __LINE__, #cond);                                    \
    }                                                                                  \
  } while (0)

unsigned char pattern_byte(std::uint64_t seed, std::uint32_t index) {
  std::uint64_t h = seed ^ (static_cast<std::uint64_t>(index) *
                            0x9E3779B97F4A7C15ULL);
  h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
  h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
  h ^= h >> 31;
  const unsigned shift = static_cast<unsigned>((index * 7u) & 56u);
  return static_cast<unsigned char>((h >> shift) & 0xFFu);
}

void fill_pattern(unsigned char* destination, std::uint32_t length,
                  std::uint64_t seed) {
  for (std::uint32_t i = 0; i < length; ++i) {
    destination[i] = pattern_byte(seed, i);
  }
}

bool verify_pattern(const unsigned char* source, std::uint32_t length,
                    std::uint64_t seed) {
  for (std::uint32_t i = 0; i < length; ++i) {
    if (source[i] != pattern_byte(seed, i)) {
      return false;
    }
  }
  return true;
}

bool frame_inside_segment(const gsb::Batch& batch, const gsb::FrameView& frame) {
  for (std::size_t i = 0; i < batch.segment_count(); ++i) {
    const unsigned char* begin =
        reinterpret_cast<const unsigned char*>(batch.segment_data(i));
    const unsigned char* end = begin + batch.segment_size(i);
    if (frame.bytes() >= begin &&
        frame.bytes() + frame.size() <= end) {
      return true;
    }
  }
  return false;
}

void test_basic_single_producer() {
  std::printf("[test] basic single producer\n");
  gsb::MpscRing ring(1 << 20);

  struct Spec {
    std::uint32_t length;
    std::uint64_t seed;
  };
  const std::vector<Spec> specs = {
      {0, 1},    {1, 2},   {15, 3},  {16, 4},   {17, 5},  {31, 6},
      {32, 7},   {63, 8},  {64, 9},  {255, 10}, {256, 11}, {1000, 12}};

  std::vector<gsb::Reservation> reservations;
  std::uint64_t previous_ticket = 0;
  bool have_previous = false;

  for (const Spec& spec : specs) {
    gsb::Reservation reservation = ring.reserve(spec.length);
    CHECK(reservation.valid());
    CHECK(reservation.error() == gsb::ReserveStatus::Ok);
    CHECK(reservation.payload_size() == spec.length);
    fill_pattern(reservation.bytes(), spec.length, spec.seed);

    if (have_previous) {
      CHECK(reservation.ticket() > previous_ticket);
    }
    previous_ticket = reservation.ticket();
    have_previous = true;
    reservations.push_back(std::move(reservation));
  }

  for (gsb::Reservation& reservation : reservations) {
    reservation.commit();
  }

  gsb::Batch batch = ring.poll(1 << 20);
  CHECK(!batch.empty());
  CHECK(batch.frame_count() == specs.size());
  CHECK(batch.segment_count() == 1);

  std::size_t index = 0;
  std::size_t total_payload = 0;
  std::uint64_t last_ticket = 0;
  bool first_frame = true;
  for (const gsb::FrameView& frame : batch) {
    CHECK(index < specs.size());
    CHECK(frame.size() == specs[index].length);
    CHECK(verify_pattern(frame.bytes(), frame.size(), specs[index].seed));
    CHECK(frame_inside_segment(batch, frame));
    if (!first_frame) {
      CHECK(frame.ticket() > last_ticket);
    }
    last_ticket = frame.ticket();
    first_frame = false;
    total_payload += frame.size();
    ++index;
  }

  std::size_t expected_payload = 0;
  for (const Spec& spec : specs) {
    expected_payload += spec.length;
  }
  CHECK(index == specs.size());
  CHECK(total_payload == expected_payload);
  CHECK(batch.payload_bytes() == expected_payload);

  batch.release();
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());
  CHECK(ring.outstanding_bytes() == 0);
}

void test_max_payload_fits_exactly() {
  std::printf("[test] max payload fits a fresh ring exactly\n");
  gsb::MpscRing ring(4096);
  const std::uint32_t max_payload =
      static_cast<std::uint32_t>(ring.max_payload_size());
  CHECK(max_payload == 4080);

  gsb::Reservation reservation = ring.reserve(max_payload);
  CHECK(reservation.valid());
  CHECK(reservation.payload_size() == max_payload);
  constexpr std::uint64_t seed = 0x4242;
  fill_pattern(reservation.bytes(), max_payload, seed);
  reservation.commit();

  gsb::Batch batch = ring.poll(1 << 20);
  CHECK(batch.frame_count() == 1);
  const gsb::FrameView& frame = *batch.begin();
  CHECK(frame.size() == max_payload);
  CHECK(frame.bytes()[0] == pattern_byte(seed, 0));
  CHECK(frame.bytes()[max_payload - 1] ==
        pattern_byte(seed, max_payload - 1));
  CHECK(verify_pattern(frame.bytes(), max_payload, seed));
  CHECK(frame_inside_segment(batch, frame));
  batch.release();
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());
}

void test_quota_batching() {
  std::printf("[test] quota batching\n");
  gsb::MpscRing ring(1 << 16);

  constexpr std::size_t frame_count = 200;
  std::vector<std::uint32_t> lengths(frame_count);
  std::vector<std::uint64_t> seeds(frame_count);
  std::vector<gsb::Reservation> reservations;

  for (std::size_t i = 0; i < frame_count; ++i) {
    lengths[i] = static_cast<std::uint32_t>(32 + (i % 5) * 16);  // 32..96
    seeds[i] = 0x1000 + i;
    gsb::Reservation reservation = ring.reserve(lengths[i]);
    CHECK(reservation.valid());
    fill_pattern(reservation.bytes(), lengths[i], seeds[i]);
    reservations.push_back(std::move(reservation));
  }
  for (gsb::Reservation& reservation : reservations) {
    reservation.commit();
  }

  constexpr std::size_t budget = 128;
  std::size_t delivered = 0;
  while (delivered < frame_count) {
    gsb::Batch batch = ring.poll(budget);
    CHECK(!batch.empty());
    CHECK(batch.payload_bytes() <= budget);

    for (const gsb::FrameView& frame : batch) {
      CHECK(delivered < frame_count);
      CHECK(frame.size() == lengths[delivered]);
      CHECK(verify_pattern(frame.bytes(), frame.size(), seeds[delivered]));
      CHECK(frame_inside_segment(batch, frame));
      ++delivered;
    }
    batch.release();
  }

  CHECK(delivered == frame_count);
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());
}

void test_targeted_wrap_view() {
  std::printf("[test] targeted wrap / two-segment view\n");
  gsb::MpscRing ring(4096);

  // payload 32 -> record total align16(16+32)=48. 85 records occupy 4080 bytes.
  for (int i = 0; i < 85; ++i) {
    gsb::Reservation reservation = ring.reserve(32);
    CHECK(reservation.valid());
    fill_pattern(reservation.bytes(), 32, 0x2000 + static_cast<std::uint64_t>(i));
    reservation.commit();
  }

  {
    gsb::Batch batch = ring.poll(1 << 20);
    CHECK(batch.frame_count() == 85);
    CHECK(batch.segment_count() == 1);
    std::size_t count = 0;
    for (const gsb::FrameView& frame : batch) {
      CHECK(frame.size() == 32);
      CHECK(verify_pattern(frame.bytes(), 32, 0x2000 + count));
      ++count;
    }
    CHECK(count == 85);
    batch.release();
  }
  CHECK(ring.consumed_cursor() == 4080);

  // Next reservation starts at monotonic 4080 (physical 4080): 4080+48>4096,
  // so a 16-byte SKIP gap is claimed and the frame lands at physical 0 with
  // monotonic ticket 4096.
  gsb::Reservation wrapped = ring.reserve(32);
  CHECK(wrapped.valid());
  CHECK(wrapped.ticket() == 4096);
  fill_pattern(wrapped.bytes(), 32, 0xABCDEF);
  wrapped.commit();

  gsb::Batch batch = ring.poll(1 << 20);
  CHECK(batch.frame_count() == 1);
  CHECK(batch.segment_count() == 2);
  CHECK(batch.start_position() == 4080);
  CHECK(batch.end_position() == 4144);
  CHECK(batch.segment_size(0) == 16);  // SKIP record at ring tail
  CHECK(batch.segment_size(1) == 48);  // wrapped frame record at offset 0

  const gsb::FrameView& frame = *batch.begin();
  CHECK(frame.ticket() == 4096);
  CHECK(frame.size() == 32);
  CHECK(verify_pattern(frame.bytes(), 32, 0xABCDEF));
  CHECK(frame.data() == batch.segment_data(1) + sizeof(gsb::RecordHeader));
  CHECK(frame_inside_segment(batch, frame));

  batch.release();
  CHECK(ring.consumed_cursor() == 4144);
  CHECK(ring.reserved_cursor() == 4144);
}

void test_wrap_cancel_conservation() {
  std::printf("[test] wrap + cancel byte conservation\n");
  gsb::MpscRing ring(4096);

  for (int i = 0; i < 85; ++i) {
    gsb::Reservation reservation = ring.reserve(32);
    CHECK(reservation.valid());
    reservation.commit();
  }
  {
    gsb::Batch batch = ring.poll(1 << 20);
    CHECK(batch.frame_count() == 85);
    batch.release();
  }
  CHECK(ring.consumed_cursor() == 4080);

  // Cancel the frame that would wrap; the SKIP remains committed.
  gsb::Reservation canceled = ring.reserve(32);
  CHECK(canceled.valid());
  CHECK(canceled.ticket() == 4096);
  canceled.cancel();

  gsb::Batch batch = ring.poll(1 << 20);
  CHECK(batch.empty());
  CHECK(batch.frame_count() == 0);
  CHECK(batch.segment_count() == 2);
  CHECK(batch.start_position() == 4080);
  CHECK(batch.end_position() == 4144);
  batch.release();

  CHECK(ring.consumed_cursor() == 4144);
  CHECK(ring.reserved_cursor() == 4144);
  CHECK(ring.outstanding_bytes() == 0);

  // Reuse the ring for a normal committed frame after the canceled wrap.
  gsb::Reservation next = ring.reserve(16);
  CHECK(next.valid());
  fill_pattern(next.bytes(), 16, 0x77);
  next.commit();
  gsb::Batch again = ring.poll(1 << 20);
  CHECK(again.frame_count() == 1);
  CHECK(verify_pattern(again.begin()->bytes(), 16, 0x77));
  again.release();
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());
}

void test_full_returns_and_recovery() {
  std::printf("[test] full returns without blocking and recovers\n");
  gsb::MpscRing ring(4096);

  std::vector<gsb::Reservation> held;
  bool saw_full = false;
  for (int i = 0; i < 100000; ++i) {
    gsb::Reservation reservation = ring.reserve(128);  // record total 144
    if (!reservation.valid()) {
      CHECK(reservation.error() == gsb::ReserveStatus::Full);
      saw_full = true;
      break;
    }
    std::memset(reservation.bytes(), 0x5A, 128);
    held.push_back(std::move(reservation));
  }
  CHECK(saw_full);
  CHECK(!held.empty());

  gsb::Reservation retry = ring.reserve(128);
  CHECK(!retry.valid());
  CHECK(retry.error() == gsb::ReserveStatus::Full);

  const std::size_t count = held.size();
  for (gsb::Reservation& reservation : held) {
    reservation.commit();
  }

  std::size_t delivered = 0;
  while (delivered < count) {
    gsb::Batch batch = ring.poll(1 << 20);
    CHECK(!batch.empty());
    for (const gsb::FrameView& frame : batch) {
      CHECK(frame.size() == 128);
      for (std::uint32_t i = 0; i < frame.size(); ++i) {
        CHECK(frame.bytes()[i] == 0x5A);
      }
      ++delivered;
    }
    batch.release();
  }
  CHECK(delivered == count);
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());

  gsb::Reservation recovered = ring.reserve(64);
  CHECK(recovered.valid());
  recovered.commit();
  gsb::Batch batch = ring.poll(1 << 20);
  CHECK(batch.frame_count() == 1);
  batch.release();
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());

  gsb::Reservation too_large = ring.reserve(ring.max_payload_size() + 1);
  CHECK(!too_large.valid());
  CHECK(too_large.error() == gsb::ReserveStatus::TooLarge);
}

struct ModelEntry {
  std::uint64_t ticket = 0;
  std::uint32_t length = 0;
  std::uint64_t seed = 0;
  bool committed = false;
  bool canceled = false;
  bool delivered = false;
};

void test_producer_chunked_leases() {
  std::printf("[test] Producer chunk leases / flush conservation\n");
  gsb::MpscRing ring(4096);
  gsb::Producer producer(ring, 256);  // small leases -> many boundaries/wraps

  struct Spec {
    std::uint32_t length;
    std::uint64_t seed;
    bool canceled;
  };
  std::vector<Spec> specs;
  std::unordered_map<std::uint64_t, std::size_t> ticket_to_index;

  std::uint64_t traversed_bytes = 0;
  std::size_t delivered = 0;
  std::uint64_t wrap_batches = 0;

  auto drain = [&](std::size_t budget) {
    for (;;) {
      gsb::Batch batch = ring.poll(budget);
      traversed_bytes += batch.end_position() - batch.start_position();
      if (batch.segment_count() == 2) {
        ++wrap_batches;
      }
      for (const gsb::FrameView& frame : batch) {
        auto found = ticket_to_index.find(frame.ticket());
        CHECK(found != ticket_to_index.end());
        if (found == ticket_to_index.end()) {
          continue;
        }
        const Spec& spec = specs[found->second];
        CHECK(!spec.canceled);
        CHECK(frame.size() == spec.length);
        CHECK(verify_pattern(frame.bytes(), frame.size(), spec.seed));
        CHECK(frame_inside_segment(batch, frame));
        ++delivered;
      }
      batch.release();
      if (batch.frame_count() == 0) {
        break;
      }
    }
  };

  constexpr int total_frames = 2000;
  for (int frame = 0; frame < total_frames; ++frame) {
    const std::uint32_t length =
        static_cast<std::uint32_t>((frame * 37 + (frame / 17) * 13) % 200);
    const std::uint64_t seed =
        0x50524F441234ULL ^ (static_cast<std::uint64_t>(frame) << 8);
    gsb::Reservation reservation = producer.reserve(length);
    CHECK(reservation.valid());
    if (!reservation.valid()) {
      continue;
    }
    fill_pattern(reservation.bytes(), length, seed);
    const std::uint64_t ticket = reservation.ticket();
    const bool canceled = (frame % 7 == 0);
    const std::size_t index = specs.size();
    specs.push_back(Spec{length, seed, canceled});
    ticket_to_index.emplace(ticket, index);
    if (canceled) {
      reservation.cancel();
    } else {
      reservation.commit();
    }
    drain(1u << 20);  // pace the single-threaded consumer with the producer
  }

  producer.flush();  // emits the final lease tail SKIP
  drain(1u << 20);

  std::size_t committed_count = 0;
  std::size_t canceled_count = 0;
  for (const Spec& spec : specs) {
    if (spec.canceled) {
      ++canceled_count;
    } else {
      ++committed_count;
    }
  }
  CHECK(delivered == committed_count);
  CHECK(delivered + canceled_count == specs.size());
  CHECK(wrap_batches > 0);  // small ring + 256B leases must cross the tail
  CHECK(traversed_bytes == ring.reserved_cursor());
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());
  CHECK(ring.outstanding_bytes() == 0);
}

void test_randomized_reference_model() {
  std::printf("[test] randomized reference model (reserve/commit/cancel/poll)\n");
  gsb::MpscRing ring(8192);
  std::mt19937_64 rng(0xC0FFEE1234ULL);

  std::vector<ModelEntry> model;
  std::vector<gsb::Reservation> reservations;
  std::vector<std::size_t> active;
  std::unordered_map<std::uint64_t, std::size_t> ticket_to_index;

  std::uint64_t traversed_bytes = 0;
  std::size_t delivered_count = 0;

  auto consume_available = [&](std::size_t budget) {
    gsb::Batch batch = ring.poll(budget);
    traversed_bytes += batch.end_position() - batch.start_position();
    CHECK(batch.segment_count() <= 2);
    std::size_t segment_bytes = 0;
    for (std::size_t i = 0; i < batch.segment_count(); ++i) {
      segment_bytes += batch.segment_size(i);
    }
    CHECK(segment_bytes == batch.end_position() - batch.start_position());

    for (const gsb::FrameView& frame : batch) {
      auto found = ticket_to_index.find(frame.ticket());
      CHECK(found != ticket_to_index.end());
      if (found == ticket_to_index.end()) {
        continue;
      }
      ModelEntry& entry = model[found->second];
      CHECK(entry.committed);
      CHECK(!entry.canceled);
      CHECK(!entry.delivered);
      CHECK(frame.size() == entry.length);
      CHECK(verify_pattern(frame.bytes(), frame.size(), entry.seed));
      CHECK(frame_inside_segment(batch, frame));
      entry.delivered = true;
      ++delivered_count;
    }
    batch.release();
  };

  constexpr int steps = 20000;
  for (int step = 0; step < steps; ++step) {
    const int action = static_cast<int>(rng() % 10);

    if (action < 5 && model.size() < 80) {
      const std::uint32_t length = static_cast<std::uint32_t>(rng() % 401);
      const std::uint64_t seed = rng();
      gsb::Reservation reservation = ring.reserve(length);
      if (!reservation.valid()) {
        CHECK(reservation.error() == gsb::ReserveStatus::Full);
        continue;
      }
      fill_pattern(reservation.bytes(), length, seed);
      const std::uint64_t ticket = reservation.ticket();
      const std::size_t index = model.size();
      model.push_back(ModelEntry{ticket, length, seed, false, false, false});
      ticket_to_index.emplace(ticket, index);
      reservations.push_back(std::move(reservation));
      active.push_back(index);
    } else if (action < 8 && !active.empty()) {
      const std::size_t pick = static_cast<std::size_t>(rng() % active.size());
      const std::size_t index = active[pick];
      active[pick] = active.back();
      active.pop_back();
      if (rng() & 1ULL) {
        reservations[index].commit();
        model[index].committed = true;
      } else {
        reservations[index].cancel();
        model[index].canceled = true;
      }
    } else {
      consume_available(static_cast<std::size_t>(1 + rng() % 2048));
    }
  }

  // Terminate every still-active reservation as committed.
  for (std::size_t index : active) {
    reservations[index].commit();
    model[index].committed = true;
  }
  active.clear();

  for (;;) {
    gsb::Batch batch = ring.poll(1u << 30);
    traversed_bytes += batch.end_position() - batch.start_position();
    if (batch.frame_count() == 0) {
      batch.release();
      break;
    }
    for (const gsb::FrameView& frame : batch) {
      auto found = ticket_to_index.find(frame.ticket());
      CHECK(found != ticket_to_index.end());
      if (found == ticket_to_index.end()) {
        continue;
      }
      ModelEntry& entry = model[found->second];
      CHECK(entry.committed);
      CHECK(!entry.delivered);
      CHECK(frame.size() == entry.length);
      CHECK(verify_pattern(frame.bytes(), frame.size(), entry.seed));
      entry.delivered = true;
      ++delivered_count;
    }
    batch.release();
  }

  std::size_t committed_count = 0;
  std::size_t canceled_count = 0;
  for (const ModelEntry& entry : model) {
    if (entry.committed) {
      ++committed_count;
      CHECK(entry.delivered);
    }
    if (entry.canceled) {
      ++canceled_count;
      CHECK(!entry.delivered);
    }
  }
  CHECK(delivered_count == committed_count);
  CHECK(delivered_count + canceled_count == model.size());
  CHECK(traversed_bytes == ring.reserved_cursor());
  CHECK(ring.consumed_cursor() == ring.reserved_cursor());
  CHECK(ring.outstanding_bytes() == 0);
}

}  // namespace

int main() {
  test_basic_single_producer();
  test_max_payload_fits_exactly();
  test_quota_batching();
  test_targeted_wrap_view();
  test_wrap_cancel_conservation();
  test_full_returns_and_recovery();
  test_producer_chunked_leases();
  test_randomized_reference_model();

  std::printf("\nunit checks=%d failures=%d\n", g_checks, g_failures);
  if (g_failures != 0) {
    std::fprintf(stderr, "UNIT TESTS FAILED\n");
    return 1;
  }
  std::printf("UNIT TESTS PASSED\n");
  return 0;
}

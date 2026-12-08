// Minimal single-consumer / single-producer usage of gsb::MpscRing.
// The same reserve/commit/poll API is safe to call from many producer threads.

#include "gsb/mpsc_ring.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>

int main() {
  gsb::MpscRing ring(4096);

  // Reserve a variable-length tensor frame, write it, then publish.
  const char tensor[] = "hello-tensor-payload";
  gsb::Reservation frame = ring.reserve(sizeof(tensor) - 1);
  if (!frame.valid()) {
    std::fprintf(stderr, "reserve failed: %d\n",
                 static_cast<int>(frame.error()));
    return 1;
  }
  std::memcpy(frame.bytes(), tensor, sizeof(tensor) - 1);
  frame.commit();

  // A canceled reservation is withdrawn and its bytes are reclaimed by the
  // consumer frontier through the normal ledger.
  gsb::Reservation dropped = ring.reserve(64);
  if (dropped.valid()) {
    std::memset(dropped.bytes(), 0xCD, dropped.payload_size());
    dropped.cancel();
  }

  // Batch-pull up to 1 MiB of payload; frames are zero-copy read-only views.
  gsb::Batch batch = ring.poll(1u << 20);
  std::printf("batch frames=%zu segments=%zu payload=%zu bytes\n",
              batch.frame_count(), batch.segment_count(),
              batch.payload_bytes());
  for (const gsb::FrameView& view : batch) {
    std::printf("frame ticket=%llu size=%u data=%.*s\n",
                static_cast<unsigned long long>(view.ticket()), view.size(),
                static_cast<int>(view.size()),
                reinterpret_cast<const char*>(view.data()));
  }
  batch.release();

  std::printf("ledger cursor=%llu consumed=%llu\n",
              static_cast<unsigned long long>(ring.reserved_cursor()),
              static_cast<unsigned long long>(ring.consumed_cursor()));
  return 0;
}

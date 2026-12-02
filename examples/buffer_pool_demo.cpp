#include "clockpro/clockpro.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace {

constexpr size_t kPageSize = 4096;

struct PageFrame {
    uint64_t page_id = 0;
    std::vector<unsigned char> bytes;
    explicit PageFrame(uint64_t id) : page_id(id), bytes(kPageSize, 0) {}
};

// Minimal embeddable buffer pool: CLOCK-Pro decides which frame loses its
// page; the pool owns frames and simulates disk writeback/read.
class BufferPool {
public:
    explicit BufferPool(size_t frame_count) : engine_(frame_count) {
        engine_.set_writeback_callback([this](const uint64_t& id) {
            flush_page(id);
        });
    }

    // Returns a borrowed frame pointer; release it with unpin_page().
    PageFrame* pin_page(uint64_t page_id, bool mutate) {
        auto result = engine_.touch(page_id);
        if (result == clockpro::AccessResult::NoEvictablePage) {
            throw std::runtime_error("buffer pool fully pinned");
        }
        if (result != clockpro::AccessResult::Hit) {
            load_page(page_id);
        }
        if (!engine_.pin(page_id)) {
            throw std::runtime_error("failed to pin resident page");
        }
        if (mutate && !engine_.mark_dirty(page_id)) {
            throw std::runtime_error("failed to mark page dirty");
        }
        return frames_.at(page_id).get();
    }

    void unpin_page(uint64_t page_id) {
        if (!engine_.unpin(page_id)) {
            throw std::runtime_error("unbalanced unpin");
        }
    }

    size_t resident_frames() const { return engine_.resident_size(); }
    size_t flushed_pages() const { return flushed_; }

private:
    void load_page(uint64_t page_id) {
        frames_.emplace(page_id, std::make_unique<PageFrame>(page_id));
    }

    void flush_page(uint64_t page_id) {
        // A real implementation would write frame bytes to disk.
        auto it = frames_.find(page_id);
        if (it != frames_.end()) frames_.erase(it);
        ++flushed_;
    }

    clockpro::ClockProEngine<uint64_t> engine_;
    std::unordered_map<uint64_t, std::unique_ptr<PageFrame>> frames_;
    size_t flushed_ = 0;
};

} // namespace

int main() {
    BufferPool pool(8);

    // Hot index/root pages interleaved with a large sequential table scan.
    for (int round = 0; round < 4; ++round) {
        for (uint64_t hot = 1; hot <= 3; ++hot) {
            auto* frame = pool.pin_page(hot, false);
            std::printf("touch hot page %llu (%zu resident)\n",
                        static_cast<unsigned long long>(frame->page_id),
                        pool.resident_frames());
            pool.unpin_page(hot);
        }
        for (uint64_t scan = 100; scan < 140; ++scan) {
            auto* frame = pool.pin_page(scan, scan % 10 == 0);
            pool.unpin_page(scan);
            (void)frame;
        }
    }

    std::printf("final resident frames: %zu, dirty flushes: %zu\n",
                pool.resident_frames(), pool.flushed_pages());
    return 0;
}

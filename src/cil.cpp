#include "xlog/cil.hpp"

#include "xlog/record.hpp"

namespace xlog {

CommittedItemList::CommittedItemList(std::size_t push_threshold_bytes)
    : threshold_(push_threshold_bytes) {
    live_ = std::make_shared<CilContext>();
    live_->sequence = next_sequence_++;
}

CommitResult CommittedItemList::commit(ObjectId object_id,
                                       std::vector<std::uint8_t> payload) {
    CommitResult result;
    result.context = live_;
    const std::size_t incoming_size = payload.size();

    const auto found = live_->items.find(object_id);
    if (found == live_->items.end()) {
        CilItem item;
        item.object_id = object_id;
        item.reserved_bytes = incoming_size;
        item.payload = std::move(payload);

        live_->total_payload_bytes += item.payload.size();
        live_->total_reserved_bytes += item.reserved_bytes;
        live_->log_bytes += item.payload.size() + kItemHeaderSize;
        live_->items.emplace(object_id, std::move(item));

        result.reservation_delta = static_cast<std::int64_t>(incoming_size);
        result.merged = false;
    } else {
        CilItem& existing = found->second;
        const std::size_t old_reserved = existing.reserved_bytes;
        const std::size_t old_payload_size = existing.payload.size();

        existing.payload = std::move(payload);
        existing.reserved_bytes = existing.payload.size();

        live_->total_payload_bytes =
            live_->total_payload_bytes - old_payload_size +
            existing.payload.size();
        live_->total_reserved_bytes =
            live_->total_reserved_bytes - old_reserved +
            existing.reserved_bytes;
        live_->log_bytes = live_->log_bytes -
                           (old_payload_size + kItemHeaderSize) +
                           (existing.payload.size() + kItemHeaderSize);

        // Exact reservation difference: a shrinking payload returns space,
        // a growing one consumes only the additional bytes.
        result.reservation_delta =
            static_cast<std::int64_t>(existing.reserved_bytes) -
            static_cast<std::int64_t>(old_reserved);
        result.merged = true;
    }

    result.context_reserved_bytes = live_->total_reserved_bytes;
    result.context_log_bytes = live_->log_bytes;
    return result;
}

std::shared_ptr<CilContext> CommittedItemList::freeze() {
    std::shared_ptr<CilContext> frozen = live_;
    live_ = std::make_shared<CilContext>();
    live_->sequence = next_sequence_++;
    return frozen;
}

}  // namespace xlog

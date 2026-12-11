#pragma once

#include "mxf_klv/mxf_klv.hpp"

#include <vector>

namespace mxf_klv {

struct RecordedEvent {
    Event::Type type = Event::Type::StreamStart;
    std::uint64_t offset = 0;
    std::uint64_t end_offset = 0;
    std::uint64_t length = 0;
    std::uint64_t value_offset = 0;
    std::uint64_t chunk_index = 0;
    Key key{};
    ItemClass item = ItemClass::Unknown;
    PartitionKind partition = PartitionKind::Unknown;
    PartitionStatus partition_status = PartitionStatus::Unknown;
    LengthForm length_form = LengthForm::Short;
    std::uint8_t length_field_size = 0;
    std::uint16_t local_tag = 0;
    std::uint64_t tag_offset = 0;
    ErrorInfo error;
    std::vector<Byte> data;

    static RecordedEvent copy(const Event& event) {
        RecordedEvent recorded;
        recorded.type = event.type;
        recorded.offset = event.offset;
        recorded.end_offset = event.end_offset;
        recorded.length = event.length;
        recorded.value_offset = event.value_offset;
        recorded.chunk_index = event.chunk_index;
        recorded.key = event.key;
        recorded.item = event.item;
        recorded.partition = event.partition;
        recorded.partition_status = event.partition_status;
        recorded.length_form = event.length_form;
        recorded.length_field_size = event.length_field_size;
        recorded.local_tag = event.local_tag;
        recorded.tag_offset = event.tag_offset;
        recorded.error = event.error;
        recorded.data.assign(event.data.begin(), event.data.end());
        return recorded;
    }

    bool operator==(const RecordedEvent& other) const {
        return type == other.type && offset == other.offset &&
               end_offset == other.end_offset && length == other.length &&
               value_offset == other.value_offset &&
               chunk_index == other.chunk_index && key == other.key &&
               item == other.item && partition == other.partition &&
               partition_status == other.partition_status &&
               length_form == other.length_form &&
               length_field_size == other.length_field_size &&
               local_tag == other.local_tag && tag_offset == other.tag_offset &&
               error.code == other.error.code &&
               error.offset == other.error.offset &&
               error.detail_offset == other.error.detail_offset &&
               error.message == other.error.message && data == other.data;
    }

    bool operator!=(const RecordedEvent& other) const {
        return !(*this == other);
    }
};

class RecordingListener : public EventListener {
public:
    std::vector<RecordedEvent> events;

    void on_event(const Event& event) override {
        events.push_back(RecordedEvent::copy(event));
    }
};

} // namespace mxf_klv

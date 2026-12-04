#pragma once

#include "teap/packet.hpp"

#include <vector>

namespace teap {

struct ReassemblyConfig {
    std::size_t max_message_bytes = 1024U * 1024U;
    PacketParseOptions packet_options{};
};

class FragmentAssembler {
public:
    explicit FragmentAssembler(ReassemblyConfig config = {});

    void reset() noexcept;
    bool is_assembling() const noexcept { return active_; }
    std::size_t buffered_size() const noexcept { return buffer_.size(); }
    std::uint32_t declared_length() const noexcept { return declared_length_; }

    Status feed(const TeapPacket& packet, Bytes& complete_message);
    Status feed_wire(ByteView wire, Bytes& complete_message,
                      TeapPacket* parsed_packet = nullptr);

private:
    ReassemblyConfig config_;
    bool active_ = false;
    std::uint32_t declared_length_ = 0;
    Bytes buffer_;
};

std::vector<Bytes> fragment_teap_message(ByteView message,
                                        std::size_t max_payload_per_packet,
                                        std::uint8_t identifier = 1,
                                        std::uint8_t code = EAP_CODE_REQUEST);

Status reassemble_packets(const std::vector<Bytes>& packets, Bytes& message,
                          const ReassemblyConfig& config = {});

} // namespace teap

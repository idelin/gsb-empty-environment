#pragma once

#include "rdma_guard/byte_order.hpp"
#include "rdma_guard/wire.hpp"

#include <cstdint>
#include <vector>

namespace mgtest {

// Fluent builder for well-formed (or deliberately malformed) RoCEv2 frames.
// The produced vector starts at the UDP header for buildRoceV2() and at the
// BTH for buildBth().
class FrameBuilder {
public:
    FrameBuilder& setOpcode(uint8_t opcode) {
        opcode_ = opcode;
        return *this;
    }
    FrameBuilder& setQp(uint32_t qp) {
        qp_ = qp & 0xFFFFFFu;
        return *this;
    }
    FrameBuilder& setPsn(uint32_t psn) {
        psn_ = psn & 0xFFFFFFu;
        return *this;
    }
    FrameBuilder& setPkey(uint16_t pkey) {
        pkey_ = pkey;
        return *this;
    }
    FrameBuilder& setSolicited(bool value) {
        solicited_ = value;
        return *this;
    }
    FrameBuilder& setAckRequest(bool value) {
        ack_request_ = value;
        return *this;
    }
    FrameBuilder& setUdpPorts(uint16_t source_port, uint16_t destination_port) {
        source_port_ = source_port;
        destination_port_ = destination_port;
        return *this;
    }
    FrameBuilder& setUdpLengthOverride(uint16_t length) {
        udp_length_override_ = length;
        return *this;
    }
    FrameBuilder& setReth(uint64_t virtual_address, uint32_t rkey,
                          uint32_t length) {
        has_reth_ = true;
        va_ = virtual_address;
        rkey_ = rkey;
        reth_length_ = length;
        return *this;
    }
    FrameBuilder& setPayload(const std::vector<uint8_t>& payload) {
        payload_ = payload;
        return *this;
    }
    FrameBuilder& addPayloadBytes(size_t count, uint8_t fill = 0xA5) {
        payload_.insert(payload_.end(), count, fill);
        return *this;
    }
    FrameBuilder& clearPayload() {
        payload_.clear();
        return *this;
    }

    std::vector<uint8_t> buildBth() const {
        std::vector<uint8_t> frame;
        frame.reserve(rdma_guard::wire::kBthBytes +
                      (has_reth_ ? rdma_guard::wire::kRethBytes : 0) +
                      payload_.size());

        uint8_t bth[rdma_guard::wire::kBthBytes] = {};
        bth[0] = opcode_;
        bth[1] = static_cast<uint8_t>((solicited_ ? 0x80u : 0u) |
                                      (migrate_ ? 0x40u : 0u) |
                                      ((pad_count_ & 0x3u) << 4));
        rdma_guard::wire::storeBe16(bth + 2, pkey_);
        bth[4] = 0;
        rdma_guard::wire::storeBe24(bth + 5, qp_);
        bth[8] = static_cast<uint8_t>(ack_request_ ? 0x80u : 0u);
        rdma_guard::wire::storeBe24(bth + 9, psn_);
        frame.insert(frame.end(), bth, bth + sizeof(bth));

        if (has_reth_) {
            uint8_t reth[rdma_guard::wire::kRethBytes] = {};
            rdma_guard::wire::storeBe64(reth, va_);
            rdma_guard::wire::storeBe32(reth + 8, rkey_);
            rdma_guard::wire::storeBe32(reth + 12, reth_length_);
            frame.insert(frame.end(), reth, reth + sizeof(reth));
        }

        frame.insert(frame.end(), payload_.begin(), payload_.end());
        return frame;
    }

    std::vector<uint8_t> buildRoceV2() const {
        const std::vector<uint8_t> bth_part = buildBth();
        const uint16_t udp_length =
            udp_length_override_ != 0
                ? udp_length_override_
                : static_cast<uint16_t>(rdma_guard::wire::kUdpHeaderBytes +
                                        bth_part.size());

        std::vector<uint8_t> frame;
        frame.reserve(rdma_guard::wire::kUdpHeaderBytes + bth_part.size());
        uint8_t udp[rdma_guard::wire::kUdpHeaderBytes] = {};
        rdma_guard::wire::storeBe16(udp + 0, source_port_);
        rdma_guard::wire::storeBe16(udp + 2, destination_port_);
        rdma_guard::wire::storeBe16(udp + 4, udp_length);
        rdma_guard::wire::storeBe16(udp + 6, 0);  // UDP checksum omitted
        frame.insert(frame.end(), udp, udp + sizeof(udp));
        frame.insert(frame.end(), bth_part.begin(), bth_part.end());
        return frame;
    }

private:
    uint8_t opcode_ = 0x0A;  // RC RDMA Write Only
    uint32_t qp_ = 0x000100u;
    uint32_t psn_ = 0x000001u;
    uint16_t pkey_ = 0xFFFF;
    bool solicited_ = false;
    bool migrate_ = false;
    uint8_t pad_count_ = 0;
    bool ack_request_ = false;

    uint16_t source_port_ = 40000;
    uint16_t destination_port_ = rdma_guard::kRoceV2UdpPort;
    uint16_t udp_length_override_ = 0;

    bool has_reth_ = false;
    uint64_t va_ = 0;
    uint32_t rkey_ = 0;
    uint32_t reth_length_ = 0;

    std::vector<uint8_t> payload_;
};

}  // namespace mgtest

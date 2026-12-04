#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "gsb/rpc_audit.hpp"

namespace rpc_test {

// Minimal endian-aware byte writer with alignment support.  `align(n)` pads
// with zero bytes, matching well-formed NDR producers.
class Wire {
public:
    explicit Wire(bool little_endian = true) : little_(little_endian) {}

    Wire& align(std::size_t alignment) {
        while (data_.size() % alignment != 0) data_.push_back(0);
        return *this;
    }
    Wire& pad(std::size_t count, std::uint8_t value = 0) {
        data_.insert(data_.end(), count, value);
        return *this;
    }
    Wire& u8(std::uint8_t value) {
        data_.push_back(value);
        return *this;
    }
    Wire& u16(std::uint16_t value) {
        if (little_) {
            data_.push_back(static_cast<std::uint8_t>(value & 0xff));
            data_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
        } else {
            data_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xff));
            data_.push_back(static_cast<std::uint8_t>(value & 0xff));
        }
        return *this;
    }
    Wire& u32(std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            const int shift = little_ ? 8 * i : 24 - 8 * i;
            data_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xff));
        }
        return *this;
    }
    Wire& u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            const int shift = little_ ? 8 * i : 56 - 8 * i;
            data_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xff));
        }
        return *this;
    }
    Wire& raw(const std::vector<std::uint8_t>& bytes) {
        data_.insert(data_.end(), bytes.begin(), bytes.end());
        return *this;
    }
    Wire& raw(const std::uint8_t* bytes, std::size_t count) {
        data_.insert(data_.end(), bytes, bytes + count);
        return *this;
    }
    Wire& uuid(const gsb::rpc::Uuid& value) {
        data_.insert(data_.end(), value.bytes.begin(), value.bytes.end());
        return *this;
    }
    std::size_t size() const { return data_.size(); }
    std::vector<std::uint8_t> take() { return std::move(data_); }
    const std::vector<std::uint8_t>& bytes() const { return data_; }
    std::uint8_t* mut_data() { return data_.data(); }

private:
    std::vector<std::uint8_t> data_;
    bool little_;
};

inline std::vector<std::uint8_t> build_rpc_header(
    gsb::rpc::PduType ptype, std::uint8_t flags, std::uint32_t call_id,
    std::uint16_t frag_length, std::uint16_t auth_length,
    std::uint8_t drep0 = 0x10, bool little_endian = true) {
    Wire w(little_endian);
    w.u8(5).u8(0).u8(static_cast<std::uint8_t>(ptype)).u8(flags);
    w.u8(drep0).u8(0).u8(0).u8(0);  // packed_drep
    w.u16(frag_length).u16(auth_length).u32(call_id);
    return w.take();
}

// DCE/RPC sec_trailer common header (8 bytes) plus optional token.
inline std::vector<std::uint8_t> build_auth_verifier(
    std::uint8_t auth_type, std::uint8_t auth_level, std::uint32_t context_id,
    std::uint8_t auth_pad_length = 0, std::uint8_t auth_reserved = 0,
    const std::vector<std::uint8_t>& token = {}, bool little_endian = true) {
    Wire w(little_endian);
    w.u8(auth_type).u8(auth_level).u8(auth_pad_length).u8(auth_reserved)
        .u32(context_id)
        .raw(token);
    return w.take();
}

// One complete PDU/fragment: 16-byte header + logical chunk + auth padding
// octets + authentication verifier.
inline std::vector<std::uint8_t> build_fragment(
    gsb::rpc::PduType ptype, std::uint8_t flags, std::uint32_t call_id,
    const std::vector<std::uint8_t>& chunk,
    const std::vector<std::uint8_t>* auth_verifier = nullptr,
    std::uint8_t auth_pad = 0, std::uint8_t drep0 = 0x10,
    bool little_endian = true) {
    const std::size_t auth_size = auth_verifier ? auth_verifier->size() : 0;
    const std::uint16_t frag_length = static_cast<std::uint16_t>(
        16 + chunk.size() + auth_pad + auth_size);
    std::vector<std::uint8_t> pdu =
        build_rpc_header(ptype, flags, call_id, frag_length,
                         static_cast<std::uint16_t>(auth_size), drep0,
                         little_endian);
    pdu.insert(pdu.end(), chunk.begin(), chunk.end());
    if (auth_pad != 0) pdu.insert(pdu.end(), auth_pad, 0);
    if (auth_verifier) pdu.insert(pdu.end(), auth_verifier->begin(),
                                  auth_verifier->end());
    return pdu;
}

// Split a logical PDU body into ordered fragments of at most max_chunk
// payload bytes.  The auth verifier (if any) is attached to the last
// fragment, matching connection-oriented DCE/RPC behaviour.
inline std::vector<std::vector<std::uint8_t>> split_body_fragments(
    gsb::rpc::PduType ptype, std::uint32_t call_id,
    const std::vector<std::uint8_t>& body, std::size_t max_chunk,
    const std::vector<std::uint8_t>* last_auth = nullptr,
    std::uint8_t auth_pad = 0, std::uint8_t drep0 = 0x10,
    bool little_endian = true) {
    std::vector<std::vector<std::uint8_t>> fragments;
    const std::size_t total = body.size();
    std::size_t offset = 0;
    while (true) {
        std::size_t count = std::min(max_chunk, total - offset);
        std::vector<std::uint8_t> chunk(body.begin() + offset,
                                        body.begin() + offset + count);
        const bool first = fragments.empty();
        const bool last = offset + count == total;
        std::uint8_t flags =
            static_cast<std::uint8_t>((first ? gsb::rpc::PFC_FIRST_FRAG : 0) |
                                      (last ? gsb::rpc::PFC_LAST_FRAG : 0));
        const std::vector<std::uint8_t>* auth = last ? last_auth : nullptr;
        const std::uint8_t pad = last ? auth_pad : 0;
        fragments.push_back(
            build_fragment(ptype, flags, call_id, chunk, auth, pad, drep0,
                           little_endian));
        offset += count;
        if (last) break;
    }
    return fragments;
}

struct ContextSpec {
    std::uint16_t cont_id = 1;
    gsb::rpc::Uuid abstract_syntax;
    std::uint32_t abstract_version = 1;
    gsb::rpc::Uuid transfer_syntax;
    std::uint32_t transfer_version = 2;
    std::uint8_t transfer_count = 1;
};

// Bind / Alter_Context p_context_list body (everything after the 16-byte
// RPC header).
inline std::vector<std::uint8_t> build_context_list_body(
    const std::vector<ContextSpec>& contexts, bool little_endian = true,
    std::uint16_t max_xmit_frag = 5840, std::uint16_t max_recv_frag = 5840,
    std::uint32_t assoc_group = 0x1234) {
    Wire w(little_endian);
    w.u16(max_xmit_frag).u16(max_recv_frag).u32(assoc_group);
    w.u16(static_cast<std::uint16_t>(contexts.size())).u16(0);
    for (const ContextSpec& ctx : contexts) {
        w.u16(ctx.cont_id)
            .u8(ctx.transfer_count)
            .u8(0)
            .uuid(ctx.abstract_syntax)
            .u32(ctx.abstract_version)
            .uuid(ctx.transfer_syntax)
            .u32(ctx.transfer_version);
        for (std::uint8_t extra = 1; extra < ctx.transfer_count; ++extra) {
            w.uuid(ctx.transfer_syntax).u32(ctx.transfer_version);
        }
    }
    return w.take();
}

inline std::vector<std::uint8_t> build_context_pdu(
    gsb::rpc::PduType ptype, std::uint32_t call_id,
    const std::vector<ContextSpec>& contexts,
    const std::vector<std::uint8_t>* auth = nullptr,
    std::uint8_t auth_pad = 0, std::uint8_t drep0 = 0x10,
    bool little_endian = true) {
    auto body = build_context_list_body(contexts, little_endian);
    return build_fragment(ptype,
                          gsb::rpc::PFC_FIRST_FRAG | gsb::rpc::PFC_LAST_FRAG,
                          call_id, body, auth, auth_pad, drep0, little_endian);
}

// Request PDU body after the RPC header: alloc_hint, p_cont_id, opnum and
// optionally a 16-byte object UUID, then the NDR stub.
inline std::vector<std::uint8_t> build_request_body(
    std::uint16_t cont_id, std::uint16_t opnum,
    const std::vector<std::uint8_t>& stub,
    std::uint32_t alloc_hint = 0x1000,
    const gsb::rpc::Uuid* object_uuid = nullptr,
    bool little_endian = true) {
    Wire w(little_endian);
    w.u32(alloc_hint).u16(cont_id).u16(opnum);
    if (object_uuid != nullptr) w.uuid(*object_uuid);
    w.raw(stub);
    return w.take();
}

inline std::vector<std::uint8_t> build_request_pdu(
    std::uint32_t call_id, std::uint16_t cont_id, std::uint16_t opnum,
    const std::vector<std::uint8_t>& stub,
    std::uint8_t flags = gsb::rpc::PFC_FIRST_FRAG | gsb::rpc::PFC_LAST_FRAG,
    const gsb::rpc::Uuid* object_uuid = nullptr,
    const std::vector<std::uint8_t>* auth = nullptr,
    bool little_endian = true) {
    auto body = build_request_body(cont_id, opnum, stub, 0x1000, object_uuid,
                                   little_endian);
    return build_fragment(gsb::rpc::PduType::Request, flags, call_id, body,
                          auth, 0, 0x10, little_endian);
}

// Concatenate PDUs into one capture blob.
inline std::vector<std::uint8_t> concatenate(
    const std::vector<std::vector<std::uint8_t>>& pdus) {
    std::vector<std::uint8_t> blob;
    for (const auto& pdu : pdus) {
        blob.insert(blob.end(), pdu.begin(), pdu.end());
    }
    return blob;
}

}  // namespace rpc_test

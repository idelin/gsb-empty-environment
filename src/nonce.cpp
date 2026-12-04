#include "isa100/nonce.hpp"

namespace isa100 {

const char* layer_name(Layer layer) {
    switch (layer) {
        case Layer::DataLink:
            return "DataLink";
        case Layer::Transport:
            return "Transport";
    }
    return "Unknown";
}

const char* frame_class_name(FrameClass frame_class) {
    switch (frame_class) {
        case FrameClass::JoinRequest:
            return "JoinRequest";
        case FrameClass::JoinResponse:
            return "JoinResponse";
        case FrameClass::KeyManagement:
            return "KeyManagement";
        case FrameClass::SessionData:
            return "SessionData";
        case FrameClass::ControlCommand:
            return "ControlCommand";
        case FrameClass::GenericData:
            return "GenericData";
    }
    return "Unknown";
}

std::uint64_t eui64_to_u64(const std::array<Byte, 8>& eui64) {
    return get_be64(eui64.data());
}

std::array<Byte, 8> u64_to_eui64(std::uint64_t eui64) {
    std::array<Byte, 8> result{};
    put_be64(result.data(), eui64);
    return result;
}

std::array<Byte, 5> encode_timing_block(const NonceContext& context) {
    std::array<Byte, 5> timing{};
    if (context.layer == Layer::DataLink) {
        put_be40(timing.data(), context.asn);
    } else {
        timing[0] = kTransportTimingMarker;
        put_be32(timing.data() + 1, context.time_counter);
    }
    return timing;
}

std::array<Byte, kNonceBytes> build_nonce(const NonceContext& context) {
    std::array<Byte, kNonceBytes> nonce{};
    for (std::size_t i = 0; i < 8; ++i) {
        nonce[i] = context.eui64[i];
    }
    const std::array<Byte, 5> timing = encode_timing_block(context);
    for (std::size_t i = 0; i < 5; ++i) {
        nonce[8 + i] = timing[i];
    }
    return nonce;
}

Status validate_nonce_context(const NonceContext& context) {
    if (context.layer == Layer::DataLink && context.asn > 0xFFFFFFFFFFULL) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "Data-link ASN must fit in 40 bits");
    }
    return Status::success();
}

} // namespace isa100

#include "toast/pointer.h"

namespace toast {

Bytes ToastPointer::encode() const {
    if (!isWellFormed()) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "ToastPointer::encode: unknown compression algorithm");
    }
    Bytes wire(WIRE_SIZE, 0u);
    wire[0] = kMagic;
    wire[1] = static_cast<std::uint8_t>(algo);
    putU32Le(wire.data() + 2, rawSize);
    putU32Le(wire.data() + 6, extSize);
    putU32Le(wire.data() + 10, valueId);
    putU32Le(wire.data() + 14, toastRelId);
    return wire;
}

ToastPointer ToastPointer::decode(ByteView wire) {
    if (wire.size() != WIRE_SIZE) {
        throw ToastError(ErrorCode::CorruptData,
                         "ToastPointer::decode: wire image must be exactly 18 bytes");
    }
    if (wire[0] != kMagic) {
        throw ToastError(ErrorCode::CorruptData,
                         "ToastPointer::decode: bad magic tag");
    }
    const auto algoByte = wire[1];
    if (algoByte > static_cast<std::uint8_t>(CompressionAlgo::Pglz)) {
        throw ToastError(ErrorCode::CorruptData,
                         "ToastPointer::decode: unknown compression algorithm id");
    }

    ToastPointer pointer;
    pointer.algo = static_cast<CompressionAlgo>(algoByte);
    pointer.rawSize = getU32Le(wire.data() + 2);
    pointer.extSize = getU32Le(wire.data() + 6);
    pointer.valueId = getU32Le(wire.data() + 10);
    pointer.toastRelId = getU32Le(wire.data() + 14);
    return pointer;
}

bool ToastPointer::isWellFormed() const noexcept {
    return algo == CompressionAlgo::None || algo == CompressionAlgo::Pglz;
}

bool ToastPointer::operator==(const ToastPointer& other) const noexcept {
    return rawSize == other.rawSize && extSize == other.extSize &&
           valueId == other.valueId && toastRelId == other.toastRelId &&
           algo == other.algo;
}

bool ToastPointer::operator!=(const ToastPointer& other) const noexcept {
    return !(*this == other);
}

Bytes wrapCompressedEnvelope(CompressionAlgo algo, std::uint32_t rawSize,
                            const Bytes& compressedPayload) {
    Bytes envelope;
    envelope.reserve(kCompressedEnvelopeHeaderSize + compressedPayload.size());
    envelope.push_back(static_cast<std::uint8_t>(algo));
    std::uint8_t sizeBytes[4] = {0, 0, 0, 0};
    putU32Le(sizeBytes, rawSize);
    envelope.insert(envelope.end(), sizeBytes, sizeBytes + 4);
    envelope.insert(envelope.end(), compressedPayload.begin(),
                    compressedPayload.end());
    return envelope;
}

void unwrapCompressedEnvelope(ByteView envelope, CompressionAlgo& algo,
                              std::uint32_t& rawSize, ByteView& payload) {
    if (envelope.size() < kCompressedEnvelopeHeaderSize) {
        throw ToastError(ErrorCode::CorruptData,
                         "compressed envelope is shorter than its header");
    }
    const std::uint8_t algoByte = envelope[0];
    if (algoByte > static_cast<std::uint8_t>(CompressionAlgo::Pglz)) {
        throw ToastError(ErrorCode::CorruptData,
                         "compressed envelope: unknown algorithm id");
    }
    algo = static_cast<CompressionAlgo>(algoByte);
    rawSize = getU32Le(envelope.data() + 1);
    payload = ByteView(envelope.data() + kCompressedEnvelopeHeaderSize,
                       envelope.size() - kCompressedEnvelopeHeaderSize);
}

CompressionAlgo peekEnvelopeAlgo(ByteView envelope) {
    if (envelope.size() < kCompressedEnvelopeHeaderSize) {
        throw ToastError(ErrorCode::CorruptData,
                         "compressed envelope is shorter than its header");
    }
    const std::uint8_t algoByte = envelope[0];
    if (algoByte > static_cast<std::uint8_t>(CompressionAlgo::Pglz)) {
        throw ToastError(ErrorCode::CorruptData,
                         "compressed envelope: unknown algorithm id");
    }
    return static_cast<CompressionAlgo>(algoByte);
}

}  // namespace toast

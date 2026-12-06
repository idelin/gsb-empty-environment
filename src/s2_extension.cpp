#include "s2/s2_extension.hpp"

#include <cstring>

namespace s2 {

namespace {

S2Status appendTlv(ByteVector& output, std::uint8_t type, bool critical, ByteSpan value) {
    if (value.size() > 0xFFU) {
        return S2Status::InvalidArgument;
    }
    output.push_back(static_cast<Byte>((critical ? kS2CriticalBit : 0) | (type & 0x7FU)));
    output.push_back(static_cast<Byte>(value.size()));
    appendBytes(output, value.data(), value.size());
    return S2Status::Ok;
}

}  // namespace

ByteVector makeSpanTlv(const SpanEntropy& span, bool critical) {
    ByteVector result;
    appendTlv(result, kS2ExtensionSpan, critical, ByteSpan(span));
    return result;
}

ByteVector makeMpanTlv(const MpanExtensionValue& mpan, bool critical) {
    ByteVector value;
    value.reserve(1 + mpan.inner_state.size());
    value.push_back(mpan.group_id);
    appendBytes(value, mpan.inner_state.data(), mpan.inner_state.size());
    ByteVector result;
    appendTlv(result, kS2ExtensionMpan, critical, ByteSpan(value));
    return result;
}

ByteVector makeMgrpTlv(std::uint8_t group) {
    ByteVector result;
    Byte value = group;
    appendTlv(result, kS2ExtensionMgrp, false, ByteSpan(&value, 1));
    return result;
}

ByteVector makeMosTlv(std::uint8_t value) {
    ByteVector result;
    appendTlv(result, kS2ExtensionMos, false, ByteSpan(&value, 1));
    return result;
}

S2Status encodeS2Extension(const S2Extension& extension, ByteVector& output) {
    output.clear();
    output.reserve(1 + 4 + (extension.has_span ? 18 : 0) +
                   (extension.has_mpan ? 20 : 0) +
                   (extension.has_mgrp ? 3 : 0) + (extension.has_mos ? 3 : 0) +
                   extension.unknown.size() * 4);
    output.push_back(extension.key_bits);

    if (extension.has_span) {
        S2Status status = appendTlv(output, kS2ExtensionSpan, false, ByteSpan(extension.span));
        if (status != S2Status::Ok) {
            return status;
        }
    }
    if (extension.has_mpan) {
        ByteVector mpan_value;
        mpan_value.push_back(extension.mpan.group_id);
        appendBytes(mpan_value, extension.mpan.inner_state.data(),
                    extension.mpan.inner_state.size());
        S2Status status = appendTlv(output, kS2ExtensionMpan, false, ByteSpan(mpan_value));
        if (status != S2Status::Ok) {
            return status;
        }
    }
    if (extension.has_mgrp) {
        S2Status status = appendTlv(output, kS2ExtensionMgrp, false,
                                    ByteSpan(&extension.mgrp, 1));
        if (status != S2Status::Ok) {
            return status;
        }
    }
    if (extension.has_mos) {
        S2Status status = appendTlv(output, kS2ExtensionMos, false,
                                    ByteSpan(&extension.mos_value, 1));
        if (status != S2Status::Ok) {
            return status;
        }
    }
    for (const ExtensionTlv& unknown : extension.unknown) {
        S2Status status = appendTlv(output, unknown.type, unknown.critical,
                                   ByteSpan(unknown.value));
        if (status != S2Status::Ok) {
            return status;
        }
    }
    return S2Status::Ok;
}

S2Status decodeS2Extension(ByteSpan bytes, S2Extension& extension) {
    extension = S2Extension{};
    if (bytes.size() < 1) {
        return S2Status::TruncatedFrame;
    }
    extension.key_bits = bytes[0];

    std::size_t position = 1;
    while (position < bytes.size()) {
        if (bytes.size() - position < 2) {
            return S2Status::TruncatedFrame;
        }
        const Byte tag = bytes[position++];
        const Byte length = bytes[position++];
        if (position + length > bytes.size()) {
            return S2Status::TruncatedFrame;
        }
        ByteSpan value(bytes.data() + position, length);
        position += length;

        const bool critical = (tag & kS2CriticalBit) != 0;
        const std::uint8_t type = static_cast<std::uint8_t>(tag & 0x7FU);

        switch (type) {
            case kS2ExtensionSpan: {
                if (extension.has_span || length != kSpanEntropySize) {
                    return S2Status::MalformedExtension;
                }
                extension.has_span = true;
                std::memcpy(extension.span.data(), value.data(), kSpanEntropySize);
                break;
            }
            case kS2ExtensionMpan: {
                if (extension.has_mpan || length != 1 + kMpanInnerStateSize) {
                    return S2Status::MalformedExtension;
                }
                extension.has_mpan = true;
                extension.mpan.group_id = value[0];
                std::memcpy(extension.mpan.inner_state.data(), value.data() + 1,
                            kMpanInnerStateSize);
                break;
            }
            case kS2ExtensionMgrp: {
                if (extension.has_mgrp || length != 1) {
                    return S2Status::MalformedExtension;
                }
                extension.has_mgrp = true;
                extension.mgrp = value[0];
                break;
            }
            case kS2ExtensionMos: {
                if (extension.has_mos || (length != 0 && length != 1)) {
                    return S2Status::MalformedExtension;
                }
                extension.has_mos = true;
                extension.mos_value = length == 1 ? value[0] : 1;
                break;
            }
            default: {
                ExtensionTlv unknown;
                unknown.type = type;
                unknown.critical = critical;
                unknown.value.assign(value.data(), value.data() + value.size());
                extension.unknown.push_back(std::move(unknown));
                if (critical) {
                    return S2Status::UnknownCriticalExtension;
                }
                break;
            }
        }
    }
    return S2Status::Ok;
}

}  // namespace s2

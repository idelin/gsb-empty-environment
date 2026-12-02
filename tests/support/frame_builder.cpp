#include "support/frame_builder.hpp"

#include "knx_firewall/common.hpp"

#include <cstring>

namespace knxtest {

using knxfw::beStoreU16;
using knxfw::beStoreU48;

std::array<Byte, 6> serialFromU64(std::uint64_t value) {
    std::array<Byte, 6> serial{};
    beStoreU48(serial.data(), value);
    return serial;
}

TlvSpec makeTlv(Byte type, ByteVector data) {
    return TlvSpec{type, std::move(data)};
}

ByteVector buildCemiFrame(const CemiSpec& spec) {
    ByteVector frame;
    frame.push_back(spec.messageCode);

    ByteVector tlvChain;
    for (const TlvSpec& tlv : spec.additionalInfo) {
        tlvChain.push_back(tlv.type);
        tlvChain.push_back(static_cast<Byte>(tlv.data.size() & 0xFFu));
        tlvChain.insert(tlvChain.end(), tlv.data.begin(), tlv.data.end());
    }

    frame.push_back(static_cast<Byte>(tlvChain.size() & 0xFFu));
    frame.insert(frame.end(), tlvChain.begin(), tlvChain.end());

    frame.push_back(spec.controlField1);
    frame.push_back(spec.controlField2);

    Byte addressBytes[2];
    beStoreU16(addressBytes, spec.sourceAddress);
    frame.insert(frame.end(), addressBytes, addressBytes + 2);
    beStoreU16(addressBytes, spec.destinationAddress);
    frame.insert(frame.end(), addressBytes, addressBytes + 2);

    frame.push_back(static_cast<Byte>(spec.npdu.size() & 0xFFu));
    frame.insert(frame.end(), spec.npdu.begin(), spec.npdu.end());
    return frame;
}

ByteVector buildSecureWrapperFrame(const WrapperSpec& spec) {
    // Assemble the complete unencrypted outer header first; it doubles as the
    // CCM associated data and its bytes [8..22) are the ISO 22510 nonce.
    ByteVector outer;
    outer.reserve(knxfw::kOuterHeaderSize);

    outer.push_back(knxfw::kKnxnetIpHeaderLength);   // Header Length = 0x06
    outer.push_back(knxfw::kKnxnetIpProtocolVersion);  // Version = 0x10
    Byte u16[2];
    beStoreU16(u16, knxfw::kServiceTypeSecureWrapper);
    outer.insert(outer.end(), u16, u16 + 2);

    // Total Length covers the whole frame (22-octet outer header +
    // ciphertext + 16-octet MAC). It is part of the CCM associated data, so
    // it must be final BEFORE sealing.
    const std::size_t totalLength =
        knxfw::kOuterHeaderSize + spec.cemi.size() + knxfw::kCcmMacSize;
    beStoreU16(u16, static_cast<std::uint16_t>(totalLength));
    outer.insert(outer.end(), u16, u16 + 2);

    beStoreU16(u16, spec.sessionId);
    outer.insert(outer.end(), u16, u16 + 2);

    Byte u48[6];
    beStoreU48(u48, spec.sequence);
    outer.insert(outer.end(), u48, u48 + 6);

    outer.insert(outer.end(), spec.serial.begin(), spec.serial.end());

    beStoreU16(u16, spec.messageTag);
    outer.insert(outer.end(), u16, u16 + 2);

    // Nonce = outer[8 .. 22) = Sequence || Serial || MessageTag.
    const knxfw::ByteView nonceView(outer.data() + 8,
                                    knxfw::kIso22510NonceSize);
    const knxfw::ByteView aadView(outer.data(), outer.size());
    const knxfw::ByteView plaintextView(spec.cemi);

    const CcmSealed sealed =
        ccmEncrypt(spec.key, nonceView, aadView, plaintextView,
                   knxfw::kCcmMacSize);

    ByteVector frame = std::move(outer);
    frame.insert(frame.end(), sealed.ciphertext.begin(),
                 sealed.ciphertext.end());
    frame.insert(frame.end(), sealed.mac.begin(), sealed.mac.end());
    return frame;
}

ByteVector buildSecuredCemi(const CemiSpec& cemiSpec,
                            std::uint64_t sequence,
                            std::uint16_t sessionId,
                            const std::array<Byte, 6>& serial,
                            std::uint16_t messageTag,
                            const Aes128Key& key) {
    WrapperSpec wrapperSpec;
    wrapperSpec.sessionId = sessionId;
    wrapperSpec.sequence = sequence;
    wrapperSpec.serial = serial;
    wrapperSpec.messageTag = messageTag;
    wrapperSpec.key = key;
    wrapperSpec.cemi = buildCemiFrame(cemiSpec);
    return buildSecureWrapperFrame(wrapperSpec);
}

}  // namespace knxtest

#include "bacnet/clause24/wrapper.hpp"

#include <cstring>

#include "bacnet/clause24/hmac.hpp"

namespace bacnet::clause24 {

Control Control::fromByte(std::uint8_t value) {
    Control control;
    control.raw = value;
    control.payloadEncrypted = (value & kControlPayloadEncrypted) != 0;
    control.authenticationIncluded = (value & kControlAuthenticationIncluded) != 0;
    control.doNotUnwrap = (value & kControlDoNotUnwrap) != 0;
    control.doNotDecrypt = (value & kControlDoNotDecrypt) != 0;
    control.destinationSpecified = (value & kControlDestinationSpecified) != 0;
    control.sourceSpecified = (value & kControlSourceSpecified) != 0;
    return control;
}

Control Control::make(bool payloadEncrypted, bool authenticationIncluded,
                      bool doNotUnwrap, bool doNotDecrypt,
                      bool destinationSpecified, bool sourceSpecified) {
    Control control;
    control.payloadEncrypted = payloadEncrypted;
    control.authenticationIncluded = authenticationIncluded;
    control.doNotUnwrap = doNotUnwrap;
    control.doNotDecrypt = doNotDecrypt;
    control.destinationSpecified = destinationSpecified;
    control.sourceSpecified = sourceSpecified;
    control.raw = control.toByte();
    return control;
}

std::uint8_t Control::toByte() const {
    std::uint8_t value = 0;
    if (payloadEncrypted) value |= kControlPayloadEncrypted;
    if (authenticationIncluded) value |= kControlAuthenticationIncluded;
    if (doNotUnwrap) value |= kControlDoNotUnwrap;
    if (doNotDecrypt) value |= kControlDoNotDecrypt;
    if (destinationSpecified) value |= kControlDestinationSpecified;
    if (sourceSpecified) value |= kControlSourceSpecified;
    return value;
}

Status validateControl(const Control& control) {
    // Encryption without authentication is forbidden: encrypt-then-MAC is the
    // only supported confidential mode, and an unauthenticated ciphertext
    // would expose the stack to padding/oracle and bit-flipping attacks.
    if (control.payloadEncrypted && !control.authenticationIncluded) {
        return Error::EncryptedWithoutAuthentication;
    }
    // DoNotDecrypt asks an intermediate/router to forward ciphertext; it is
    // meaningless (and a downgrade signal) when there is no ciphertext.
    if (control.doNotDecrypt && !control.payloadEncrypted) {
        return Error::IllegalControlCombination;
    }
    return Status(Error::Ok);
}

namespace {

void encodeAddress(Bytes& out, const BACnetAddress& address) {
    putU16BE(out, address.network);
    out.push_back(static_cast<Byte>(address.mac.size() & 0xFFu));
    out.insert(out.end(), address.mac.begin(), address.mac.end());
}

Result<BACnetAddress> decodeAddress(ByteReader& reader) {
    BACnetAddress address;
    address.network = reader.readU16BE();
    const Byte length = reader.readU8();
    ByteView mac = reader.readBytes(length);
    if (reader.failed()) return Error::BadAddressLength;
    address.mac.assign(mac.begin(), mac.end());
    return address;
}

} // namespace

Result<Bytes> encodeWrapper(const WrapperHeader& header, ByteView body,
                            const std::array<Byte, 32>* hmacKey) {
    if (header.control.authenticationIncluded && hmacKey == nullptr) {
        return Error::InvalidArgument;
    }

    Bytes frame;
    frame.reserve(kFixedHeaderLength + body.size() + kSignatureLength + 16);
    frame.push_back(header.control.toByte());
    frame.push_back(header.keyRevision);
    putU16BE(frame, header.keyIdentifier);
    putU32BE(frame, header.sourceDeviceInstance);
    putU32BE(frame, header.messageId);
    putU32BE(frame, header.timestamp);

    if (header.control.destinationSpecified) {
        encodeAddress(frame, header.destination);
    }
    if (header.control.sourceSpecified) {
        encodeAddress(frame, header.source);
    }

    frame.insert(frame.end(), body.begin(), body.end());

    if (header.control.authenticationIncluded) {
        std::array<Byte, kSignatureLength> signature =
            hmacSha256Truncated128(*hmacKey, ByteView(frame));
        frame.insert(frame.end(), signature.begin(), signature.end());
    }
    return Result<Bytes>(std::move(frame));
}

Result<ParsedWrapper> parseWrapper(ByteView frame) {
    if (frame.size() < kFixedHeaderLength) {
        return Error::Truncated;
    }

    ByteReader reader(frame);
    ParsedWrapper parsed;
    WrapperHeader& header = parsed.header;

    header.control = Control::fromByte(reader.readU8());
    header.keyRevision = reader.readU8();
    header.keyIdentifier = reader.readU16BE();
    header.sourceDeviceInstance = reader.readU32BE();
    header.messageId = reader.readU32BE();
    header.timestamp = reader.readU32BE();

    if (header.control.destinationSpecified) {
        Result<BACnetAddress> destination = decodeAddress(reader);
        if (!destination.ok()) return destination.error();
        header.destination = destination.take();
    }
    if (header.control.sourceSpecified) {
        Result<BACnetAddress> source = decodeAddress(reader);
        if (!source.ok()) return source.error();
        header.source = source.take();
    }
    if (reader.failed()) return Error::Truncated;

    const std::size_t afterAddresses = reader.offset();
    const std::size_t remaining = frame.size() - afterAddresses;
    const std::size_t signatureLength =
        header.control.authenticationIncluded ? kSignatureLength : 0;

    if (remaining < signatureLength) {
        return Error::SignatureMissing;
    }

    parsed.macCoveredLength = frame.size() - signatureLength;
    const std::size_t bodyLength = remaining - signatureLength;
    ByteView bodyView = frame.subview(afterAddresses, bodyLength);
    parsed.body.assign(bodyView.begin(), bodyView.end());

    if (header.control.authenticationIncluded) {
        ByteView signatureView =
            frame.subview(frame.size() - kSignatureLength, kSignatureLength);
        parsed.signature.assign(signatureView.begin(), signatureView.end());
    }
    return Result<ParsedWrapper>(std::move(parsed));
}

std::array<Byte, kSignatureLength> computeWrapperSignature(
    ByteView coveredPrefix, const std::array<Byte, 32>& hmacKey) {
    return hmacSha256Truncated128(hmacKey, coveredPrefix);
}

bool verifyWrapperSignature(ByteView coveredPrefix,
                           ByteView signature,
                           const std::array<Byte, 32>& hmacKey) {
    std::array<Byte, kSignatureLength> expected =
        hmacSha256Truncated128(hmacKey, coveredPrefix);
    if (signature.size() != kSignatureLength) return false;
    return constantTimeEqual(expected.data(), signature.data(), kSignatureLength);
}

} // namespace bacnet::clause24

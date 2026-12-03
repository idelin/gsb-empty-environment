#include "cv2x/1609dot2.hpp"

#include <memory>
#include <utility>

#include "internal_parse.hpp"

namespace {

using namespace cv2x;

template <typename T, typename Fn>
Result<T> parseResult(const Bytes& input, Fn fn) {
    try {
        OerReader reader(input);
        T value = fn(reader);
        reader.finish();
        return Result<T>{std::move(value), Diagnostic{}};
    } catch (const OerError& e) {
        return Result<T>{std::nullopt,
                         Diagnostic{e.code(), e.offset(), e.what()}};
    }
}

HashedData parseHashedData(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    HashedData out;
    if (!choice.extension) {
        if (choice.index != 0) {
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown HashedData choice");
        }
        out.kind = HashedData::Kind::Sha256;
        out.hash = reader.readOctets(32);
        return out;
    }
    if (choice.index != 0) {
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown HashedData extension");
    }
    out.kind = HashedData::Kind::Sha384;
    out.hash = reader.readOctets(48);
    return out;
}

void parseMissingCrlIdentifier(OerReader& reader) {
    // MissingCrlIdentifier ::= SEQUENCE { cracaId HashedId3,
    //                                     crlSeries CrlSeries, ... }
    Preamble p = reader.readPreamble(true, 0);
    (void)reader.readOctets(3);
    (void)reader.readU16();
    if (p.extensionPresent) {
        internal::skipExtensionFields(reader);
    }
}

HeaderInfo parseHeaderInfo(OerReader& reader) {
    HeaderInfo out;
    out.psid = reader.readVarUint32();
    Preamble p = reader.readPreamble(true, 6);
    if (p.has(0)) {
        out.generationTime = reader.readU64();
    }
    if (p.has(1)) {
        out.expiryTime = reader.readU64();
    }
    if (p.has(2)) {
        out.generationLocation = internal::parseThreeDLocation(reader);
    }
    if (p.has(3)) {
        HashedId3 id3;
        for (std::size_t i = 0; i < id3.bytes.size(); ++i) {
            id3.bytes[i] = reader.readU8();
        }
        out.p2pcdLearningRequest = id3;
    }
    if (p.has(4)) {
        out.hasMissingCrlIdentifier = true;
        parseMissingCrlIdentifier(reader);
    }
    if (p.has(5)) {
        out.hasEncryptionKey = true;
        throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                       "HeaderInfo encryptionKey parsing is not supported");
    }
    if (p.extensionPresent) {
        internal::skipExtensionFields(reader);
    }
    return out;
}

Ieee1609Dot2Data parseDataInternal(OerReader& reader);
SignedData parseSignedDataInternal(OerReader& reader);

SignedDataPayload parseSignedDataPayload(OerReader& reader) {
    SignedDataPayload out;
    Preamble p = reader.readPreamble(true, 2);
    if (p.has(0)) {
        auto nested = std::make_shared<Ieee1609Dot2Data>(
            parseDataInternal(reader));
        out.data = std::shared_ptr<const Ieee1609Dot2Data>(std::move(nested));
    }
    if (p.has(1)) {
        out.extDataHash = parseHashedData(reader);
    }
    if (p.extensionPresent) {
        internal::skipExtensionFields(reader);
    }
    if (!out.data.has_value() && !out.extDataHash.has_value()) {
        throw OerError(ErrorCode::MissingMandatoryField, reader.position(),
                       "SignedDataPayload needs data or extDataHash");
    }
    return out;
}

SignerIdentifier parseSignerIdentifier(OerReader& reader) {
    const Choice choice = reader.readChoice(true);
    SignerIdentifier out;
    if (!choice.extension) {
        switch (choice.index) {
        case 0:
            out.kind = SignerIdentifier::Kind::Digest;
            for (std::size_t i = 0; i < out.digest.bytes.size(); ++i) {
                out.digest.bytes[i] = reader.readU8();
            }
            return out;
        case 1: {
            out.kind = SignerIdentifier::Kind::Certificate;
            const std::size_t len = reader.readSizeT();
            OerReader sub = reader.subReader(len);
            while (!sub.atEnd()) {
                const std::size_t before = sub.position();
                out.certificates.push_back(
                    internal::parseCertificateInternal(sub));
                if (sub.position() == before) {
                    throw OerError(ErrorCode::InvalidValue, sub.position(),
                                   "zero-length SignerIdentifier certificate");
                }
            }
            if (out.certificates.empty()) {
                throw OerError(ErrorCode::MissingMandatoryField,
                               reader.position(),
                               "signer certificate list is empty");
            }
            return out;
        }
        case 2:
            out.kind = SignerIdentifier::Kind::Self;
            return out;
        default:
            throw OerError(ErrorCode::InvalidChoice, reader.position(),
                           "unknown SignerIdentifier choice");
        }
    }
    throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                   "unknown SignerIdentifier extension");
}

SignedData parseSignedDataInternal(OerReader& reader) {
    SignedData out;
    out.hashId = reader.readEnum8();

    const std::size_t tbsStart = reader.position();
    out.tbsData.payload = parseSignedDataPayload(reader);
    out.tbsData.headerInfo = parseHeaderInfo(reader);
    out.tbsEncoded = reader.sliceFrom(tbsStart);

    out.signer = parseSignerIdentifier(reader);
    out.signature = internal::parseSignature(reader);
    return out;
}

Ieee1609Dot2Data parseDataInternal(OerReader& reader) {
    const std::size_t start = reader.position();
    Ieee1609Dot2Data out;
    out.protocolVersion = reader.readU8();
    if (out.protocolVersion != 3) {
        throw OerError(ErrorCode::BadVersion, reader.position() - 1,
                       "Ieee1609Dot2Data protocolVersion must be 3");
    }

    const Choice content = reader.readChoice(true);
    if (content.extension) {
        throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                       "unknown Ieee1609Dot2Content extension");
    }

    switch (content.index) {
    case 0:
        out.contentType = 0;
        out.unsecuredData = reader.readOctetsVar();
        break;
    case 1:
        out.contentType = 1;
        out.signedData = std::make_shared<SignedData>(
            parseSignedDataInternal(reader));
        break;
    case 2:
        throw OerError(ErrorCode::UnsupportedFeature, reader.position(),
                       "encryptedData is not supported");
    case 3:
        out.contentType = 3;
        out.unsecuredData = reader.readOctetsVar();
        break;
    default:
        throw OerError(ErrorCode::InvalidChoice, reader.position(),
                       "unknown Ieee1609Dot2Content choice");
    }

    out.encoded = reader.sliceFrom(start);
    return out;
}

} // namespace

namespace cv2x {

Result<Ieee1609Dot2Data> parseIeee1609Dot2Data(const Bytes& input) {
    return parseResult<Ieee1609Dot2Data>(input, [](OerReader& reader) {
        return parseDataInternal(reader);
    });
}

Result<SignedData> parseSignedData(const Bytes& input) {
    return parseResult<SignedData>(input, [](OerReader& reader) {
        return parseSignedDataInternal(reader);
    });
}

} // namespace cv2x

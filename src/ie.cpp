#include "ft_wlc/ie.hpp"

#include <utility>

namespace ft_wlc {

Status parseIeSequence(ByteView input, IeSequence& output) {
    output.elements.clear();
    std::size_t position = 0;
    while (position < input.size()) {
        if (input.size() - position < 2) {
            return failStatus(ErrorCode::TruncatedElement,
                             "IE sequence ends before ID/length");
        }
        const Byte id = input[position];
        const Byte length = input[position + 1];
        const std::size_t elementEnd = position + 2U + length;
        if (elementEnd > input.size()) {
            return failStatus(ErrorCode::TruncatedElement,
                              "IE payload extends beyond IE sequence");
        }

        Ie element;
        element.id = id;
        element.wireOffset = position;
        element.payload = toBytes(input.subspan(position + 2, length));
        element.raw = toBytes(input.subspan(position, 2U + length));
        output.elements.push_back(std::move(element));
        position = elementEnd;
    }
    return okStatus();
}

const Ie* findIe(const IeSequence& sequence, Byte id) {
    for (const Ie& element : sequence.elements) {
        if (element.id == id) return &element;
    }
    return nullptr;
}

std::vector<const Ie*> findAllIe(const IeSequence& sequence, Byte id) {
    std::vector<const Ie*> result;
    for (const Ie& element : sequence.elements) {
        if (element.id == id) result.push_back(&element);
    }
    return result;
}

std::size_t countIeSequence(ByteView input) {
    IeSequence sequence;
    if (!parseIeSequence(input, sequence)) return 0;
    return sequence.elements.size();
}

Bytes encodeIe(Byte id, ByteView payload) {
    if (payload.size() > 0xffU) {
        throw std::invalid_argument("IE payload exceeds 255 bytes");
    }
    Bytes result;
    result.reserve(2 + payload.size());
    result.push_back(id);
    result.push_back(static_cast<Byte>(payload.size()));
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}

Bytes encodeIe(Byte id, const Bytes& payload) {
    return encodeIe(id, ByteView(payload));
}

const Bytes* RsneInfo::ftAkmSuite() const {
    for (const Bytes& suite : akmSuites) {
        if (suite.size() == 4 && suite[0] == kAkmSuiteOui0 &&
            suite[1] == kAkmSuiteOui1 && suite[2] == kAkmSuiteOui2 &&
            (suite[3] == kAkmTypeFt8021X || suite[3] == kAkmTypeFtPsk)) {
            return &suite;
        }
    }
    return nullptr;
}

bool RsneInfo::usesFt8021X() const {
    const Bytes* suite = ftAkmSuite();
    return suite != nullptr && (*suite)[3] == kAkmTypeFt8021X;
}

bool RsneInfo::usesFtPsk() const {
    const Bytes* suite = ftAkmSuite();
    return suite != nullptr && (*suite)[3] == kAkmTypeFtPsk;
}

bool RsneInfo::usesFtSha384() const {
    const Bytes* suite = ftAkmSuite();
    return suite != nullptr && (*suite)[3] == kAkmTypeFtSha384;
}

Status parseRsne(const Ie& ie, RsneInfo& output) {
    output = RsneInfo{};
    output.raw = ie.raw;
    const ByteView payload(ie.payload);

    if (payload.size() < 8) {
        return failStatus(ErrorCode::InvalidRsne, "RSNE is shorter than fixed header");
    }
    output.version = loadLe16(payload.data());
    if (output.version != 1) {
        return failStatus(ErrorCode::InvalidRsne, "Unsupported RSN version");
    }

    std::size_t position = 2;
    output.groupCipher = toBytes(payload.subspan(position, 4));
    position += 4;

    std::uint16_t pairwiseCount = loadLe16(payload.data() + position);
    position += 2;
    if (payload.size() - position < static_cast<std::size_t>(pairwiseCount) * 4U) {
        return failStatus(ErrorCode::InvalidRsne, "Pairwise cipher list extends beyond RSNE");
    }
    for (std::uint16_t i = 0; i < pairwiseCount; ++i) {
        output.pairwiseCiphers.push_back(toBytes(payload.subspan(position, 4)));
        position += 4;
    }

    if (payload.size() - position < 2) {
        return failStatus(ErrorCode::InvalidRsne, "Missing AKM suite count");
    }
    std::uint16_t akmCount = loadLe16(payload.data() + position);
    position += 2;
    if (payload.size() - position < static_cast<std::size_t>(akmCount) * 4U) {
        return failStatus(ErrorCode::InvalidRsne, "AKM suite list extends beyond RSNE");
    }
    for (std::uint16_t i = 0; i < akmCount; ++i) {
        output.akmSuites.push_back(toBytes(payload.subspan(position, 4)));
        position += 4;
    }

    if (payload.size() - position >= 2) {
        output.hasRsnCapabilities = true;
        output.rsnCapabilities = loadLe16(payload.data() + position);
        position += 2;
    }

    if (payload.size() - position >= 2) {
        std::uint16_t pmkidCount = loadLe16(payload.data() + position);
        position += 2;
        const std::size_t pmkidBytes = static_cast<std::size_t>(pmkidCount) * kPmkNameLength;
        if (payload.size() - position != pmkidBytes) {
            return failStatus(ErrorCode::InvalidPmkidList,
                              "PMKID count does not match RSNE length");
        }
        for (std::uint16_t i = 0; i < pmkidCount; ++i) {
            output.pmkids.push_back(toBytes(payload.subspan(position, kPmkNameLength)));
            position += kPmkNameLength;
        }
    } else if (payload.size() - position != 0) {
        return failStatus(ErrorCode::InvalidPmkidList, "Truncated PMKID count");
    }

    if (output.akmSuites.empty() || output.ftAkmSuite() == nullptr) {
        return failStatus(ErrorCode::UnsupportedAkm,
                          "RSNE AKM is not FT-802.1X (00-0F-AC:3) or FT-PSK (00-0F-AC:4)");
    }
    return okStatus();
}

Status parseMdie(const Ie& ie, MdieInfo& output) {
    output = MdieInfo{};
    output.raw = ie.raw;
    if (ie.payload.size() != kMdiePayloadLength) {
        return failStatus(ErrorCode::InvalidMdie,
                           "MDIE payload must be exactly 3 bytes");
    }
    output.mdid = Bytes(ie.payload.begin(), ie.payload.begin() + kMdIdLength);
    output.capabilityPolicy = ie.payload[2];
    return okStatus();
}

const FtSubElement* FtieInfo::findSubElement(FtSubElementId id) const {
    for (const FtSubElement& element : subElements) {
        if (element.id == id) return &element;
    }
    return nullptr;
}

const Bytes* FtieInfo::r0khId() const {
    const FtSubElement* element = findSubElement(FtSubElementId::R0KhId);
    return element ? &element->data : nullptr;
}

const Bytes* FtieInfo::r1khId() const {
    const FtSubElement* element = findSubElement(FtSubElementId::R1KhId);
    return element ? &element->data : nullptr;
}

const Bytes* FtieInfo::gtk() const {
    const FtSubElement* element = findSubElement(FtSubElementId::Gtk);
    return element ? &element->data : nullptr;
}

const Bytes* FtieInfo::igtk() const {
    const FtSubElement* element = findSubElement(FtSubElementId::Igtk);
    return element ? &element->data : nullptr;
}

Status parseFtie(const Ie& ie, FtieInfo& output) {
    output = FtieInfo{};
    output.raw = ie.raw;
    const ByteView payload(ie.payload);
    if (payload.size() < kFtieFixedLength) {
        return failStatus(ErrorCode::InvalidFtie, "FTIE is shorter than fixed fields");
    }

    output.micControl = loadLe16(payload.data());
    output.protectedElementCount = static_cast<Byte>(output.micControl >> 8);
    output.rsnExtension = static_cast<Byte>(output.micControl & 0xffU);

    output.mic = toBytes(payload.subspan(2, kMicLength));
    output.anonce = toBytes(payload.subspan(2 + kMicLength, kNonceLength));
    output.snonce = toBytes(payload.subspan(2 + kMicLength + kNonceLength, kNonceLength));

    std::size_t position = kFtieFixedLength;
    while (position < payload.size()) {
        if (payload.size() - position < 2) {
            return failStatus(ErrorCode::TruncatedElement,
                              "FTIE sub-element header is truncated");
        }
        const Byte type = payload[position];
        const Byte length = payload[position + 1];
        position += 2;
        if (position + length > payload.size()) {
            return failStatus(ErrorCode::FtieSubelementOverflow,
                              "FTIE sub-element exceeds FTIE boundary");
        }

        FtSubElement subElement;
        subElement.type = type;
        subElement.id = static_cast<FtSubElementId>(type);
        subElement.wireOffset = position - 2;
        subElement.data = toBytes(payload.subspan(position, length));

        if (type == static_cast<Byte>(FtSubElementId::R0KhId) ||
            type == static_cast<Byte>(FtSubElementId::R1KhId)) {
            if (length == 0 || length > 48) {
                return failStatus(ErrorCode::InvalidSubelement,
                                  "KH-ID sub-element has an invalid length");
            }
            if (output.findSubElement(subElement.id) != nullptr) {
                return failStatus(ErrorCode::DuplicateKhId,
                                  "FTIE contains a duplicate critical KH-ID");
            }
        }

        output.subElements.push_back(std::move(subElement));
        position += length;
    }
    return okStatus();
}

Status parseFtElements(const IeSequence& sequence, FtElements& output) {
    output = FtElements{};

    std::vector<const Ie*> rsnes = findAllIe(sequence, kIeIdRsne);
    std::vector<const Ie*> mdies = findAllIe(sequence, kIeIdMdie);
    std::vector<const Ie*> fties = findAllIe(sequence, kIeIdFtie);
    if (rsnes.empty()) return failStatus(ErrorCode::MissingRsne, "Missing RSNE (ID 48)");
    if (mdies.empty()) return failStatus(ErrorCode::MissingMdie, "Missing MDIE (ID 54)");
    if (fties.empty()) return failStatus(ErrorCode::MissingFtie, "Missing FTIE (ID 55)");
    if (rsnes.size() != 1 || mdies.size() != 1 || fties.size() != 1) {
        return failStatus(ErrorCode::InvalidIeSequence,
                          "Protected RSNE/MDIE/FTIE must appear exactly once");
    }

    output.rsneIe = rsnes.front();
    output.mdieIe = mdies.front();
    output.ftieIe = fties.front();

    Status status = parseRsne(*output.rsneIe, output.rsne);
    if (!status) return status;
    status = parseMdie(*output.mdieIe, output.mdie);
    if (!status) return status;
    status = parseFtie(*output.ftieIe, output.ftie);
    if (!status) return status;
    return okStatus();
}

std::uint8_t expectedMicElementCount(ByteView ricIes) {
    return static_cast<std::uint8_t>(3U + countIeSequence(ricIes));
}

Status validateMicElementCount(const FtieInfo& ftie, ByteView ricIes) {
    const std::uint8_t expected = expectedMicElementCount(ricIes);
    if (ftie.protectedElementCount != expected) {
        return failStatus(ErrorCode::MicCountMismatch,
                          "FTIE MIC Element Count does not match RSNE+MDIE+FTIE+RIC count");
    }
    return okStatus();
}

}  // namespace ft_wlc

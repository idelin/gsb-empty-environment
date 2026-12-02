#pragma once

#include "ft_wlc/bytes.hpp"
#include "ft_wlc/status.hpp"

#include <cstdint>
#include <vector>

namespace ft_wlc {

constexpr Byte kIeIdSsid = 0;
constexpr Byte kIeIdRsne = 48;
constexpr Byte kIeIdMdie = 54;
constexpr Byte kIeIdFtie = 55;
constexpr Byte kIeIdFtTimeout = 56;
constexpr Byte kIeIdRicData = 57;

constexpr std::size_t kMdIdLength = 2;
constexpr std::size_t kMdiePayloadLength = 3;
constexpr std::size_t kFtieFixedLength = 82;
constexpr std::size_t kMicLength = 16;
constexpr std::size_t kNonceLength = 32;
constexpr std::size_t kPmkNameLength = 16;

constexpr Byte kAkmSuiteOui0 = 0x00;
constexpr Byte kAkmSuiteOui1 = 0x0f;
constexpr Byte kAkmSuiteOui2 = 0xac;
constexpr Byte kAkmTypeFt8021X = 3;
constexpr Byte kAkmTypeFtPsk = 4;
constexpr Byte kAkmTypeFtSha384 = 19;

enum class FtSubElementId : Byte {
    R1KhId = 1,
    Gtk = 2,
    R0KhId = 3,
    Igtk = 4
};

struct Ie {
    Byte id = 0;
    Bytes payload;
    Bytes raw;
    std::size_t wireOffset = 0;
};

struct IeSequence {
    std::vector<Ie> elements;
};

Status parseIeSequence(ByteView input, IeSequence& output);
const Ie* findIe(const IeSequence& sequence, Byte id);
std::vector<const Ie*> findAllIe(const IeSequence& sequence, Byte id);
std::size_t countIeSequence(ByteView input);

Bytes encodeIe(Byte id, ByteView payload);
Bytes encodeIe(Byte id, const Bytes& payload);

struct RsneInfo {
    Bytes raw;
    std::uint16_t version = 0;
    Bytes groupCipher;
    std::vector<Bytes> pairwiseCiphers;
    std::vector<Bytes> akmSuites;
    std::uint16_t rsnCapabilities = 0;
    std::vector<Bytes> pmkids;
    bool hasRsnCapabilities = false;

    const Bytes* ftAkmSuite() const;
    bool usesFt8021X() const;
    bool usesFtPsk() const;
    bool usesFtSha384() const;
};

Status parseRsne(const Ie& ie, RsneInfo& output);

struct MdieInfo {
    Bytes raw;
    Bytes mdid;  // Exactly two wire bytes.
    Byte capabilityPolicy = 0;
    bool overDs() const noexcept { return (capabilityPolicy & 0x01) != 0; }
};

Status parseMdie(const Ie& ie, MdieInfo& output);

struct FtSubElement {
    FtSubElementId id = FtSubElementId::R1KhId;
    Byte type = 0;
    Bytes data;
    std::size_t wireOffset = 0;
};

struct FtieInfo {
    Bytes raw;
    std::uint16_t micControl = 0;
    Byte protectedElementCount = 0;
    Byte rsnExtension = 0;
    Bytes mic;
    Bytes anonce;
    Bytes snonce;
    std::vector<FtSubElement> subElements;

    const FtSubElement* findSubElement(FtSubElementId id) const;
    const Bytes* r0khId() const;
    const Bytes* r1khId() const;
    const Bytes* gtk() const;
    const Bytes* igtk() const;
};

Status parseFtie(const Ie& ie, FtieInfo& output);

struct FtElements {
    const Ie* rsneIe = nullptr;
    const Ie* mdieIe = nullptr;
    const Ie* ftieIe = nullptr;
    RsneInfo rsne;
    MdieInfo mdie;
    FtieInfo ftie;
};

Status parseFtElements(const IeSequence& sequence, FtElements& output);

std::uint8_t expectedMicElementCount(ByteView ricIes = {});
Status validateMicElementCount(const FtieInfo& ftie, ByteView ricIes = {});

}  // namespace ft_wlc

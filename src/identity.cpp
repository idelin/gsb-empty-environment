#include "cmp/cmp.hpp"

#include <algorithm>
#include <cctype>

namespace cmp {
namespace {

ByteBuffer asBytes(const std::string& value) {
    return ByteBuffer(value.begin(), value.end());
}

std::string lowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

} // namespace

GeneralName GeneralName::rfc822(std::string value) {
    GeneralName name;
    name.type = GeneralNameType::Rfc822Name;
    name.valueDer = asBytes(value);
    name.value = std::move(value);
    return name;
}

GeneralName GeneralName::dns(std::string value) {
    GeneralName name;
    name.type = GeneralNameType::DnsName;
    name.valueDer = asBytes(value);
    name.value = std::move(value);
    return name;
}

GeneralName GeneralName::uri(std::string value) {
    GeneralName name;
    name.type = GeneralNameType::UniformResourceIdentifier;
    name.valueDer = asBytes(value);
    name.value = std::move(value);
    return name;
}

GeneralName GeneralName::ip(ByteBuffer value) {
    GeneralName name;
    name.type = GeneralNameType::IpAddress;
    name.valueDer = value;
    for (std::uint8_t byte : value) {
        if (!name.value.empty()) {
            name.value.push_back(':');
        }
        name.value += std::to_string(byte);
    }
    return name;
}

GeneralName GeneralName::directory(ByteBuffer nameDer) {
    GeneralName name;
    name.type = GeneralNameType::DirectoryName;
    name.valueDer = std::move(nameDer);
    return name;
}

GeneralName GeneralName::registeredId(std::string oid) {
    GeneralName name;
    name.type = GeneralNameType::RegisteredId;
    name.value = std::move(oid);
    return name;
}

bool GeneralName::operator==(const GeneralName& other) const noexcept {
    if (type != other.type) {
        return false;
    }

    switch (type) {
    case GeneralNameType::DnsName:
        return lowerAscii(value) == lowerAscii(other.value);
    case GeneralNameType::Rfc822Name:
    case GeneralNameType::UniformResourceIdentifier:
    case GeneralNameType::RegisteredId:
        return value == other.value;
    case GeneralNameType::IpAddress:
    case GeneralNameType::DirectoryName:
    case GeneralNameType::OtherName:
    case GeneralNameType::X400Address:
    case GeneralNameType::EdiPartyName:
        if (!valueDer.empty() || !other.valueDer.empty()) {
            return valueDer == other.valueDer;
        }
        return value == other.value;
    }
    return false;
}

std::string GeneralName::describe() const {
    switch (type) {
    case GeneralNameType::Rfc822Name:
        return "rfc822Name:" + value;
    case GeneralNameType::DnsName:
        return "dNSName:" + value;
    case GeneralNameType::UniformResourceIdentifier:
        return "uniformResourceIdentifier:" + value;
    case GeneralNameType::IpAddress:
        return "iPAddress:" + value;
    case GeneralNameType::DirectoryName:
        return "directoryName";
    case GeneralNameType::RegisteredId:
        return "registeredID:" + value;
    case GeneralNameType::OtherName:
        return "otherName";
    case GeneralNameType::X400Address:
        return "x400Address";
    case GeneralNameType::EdiPartyName:
        return "ediPartyName";
    }
    return "unknown";
}

} // namespace cmp

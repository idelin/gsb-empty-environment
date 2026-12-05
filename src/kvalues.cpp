#include "eigrpsec/kvalues.hpp"

#include <sstream>

namespace eigrpsec {

bool KValues::isGoodbyeMarker() const {
    for (uint8_t value : k) {
        if (value != 0xff) {
            return false;
        }
    }
    return true;
}

std::vector<int> KValues::differingKIndices(const KValues& other) const {
    std::vector<int> differences;
    for (int index = 0; index < 6; ++index) {
        if (k[static_cast<std::size_t>(index)] != other.k[static_cast<std::size_t>(index)]) {
            differences.push_back(index);
        }
    }
    return differences;
}

std::string KValues::describe() const {
    std::ostringstream stream;
    stream << "K1=" << static_cast<unsigned>(k[0])
           << " K2=" << static_cast<unsigned>(k[1])
           << " K3=" << static_cast<unsigned>(k[2])
           << " K4=" << static_cast<unsigned>(k[3])
           << " K5=" << static_cast<unsigned>(k[4])
           << " K6=" << static_cast<unsigned>(k[5])
           << " Hold=" << holdTimeSeconds << 's';
    return stream.str();
}

bool hasParametersTlv(const ParsedPacket& packet) {
    for (const ParsedTlv& tlv : packet.tlvs) {
        if (tlv.type == kTlvParameters) {
            return true;
        }
    }
    return false;
}

bool extractParameters(const ParsedPacket& packet, KValues& output, std::string& error) {
    const ParsedTlv* parameters = nullptr;
    for (const ParsedTlv& tlv : packet.tlvs) {
        if (tlv.type == kTlvParameters) {
            parameters = &tlv;
            break;
        }
    }
    if (parameters == nullptr) {
        return false;
    }
    if (parameters->value.size() < 8) {
        error = "Parameters TLV value must contain K1-K6 (6 octets) and Hold Time (2 octets)";
        return false;
    }

    output = KValues{};
    for (int index = 0; index < 6; ++index) {
        output.k[static_cast<std::size_t>(index)] = parameters->value[static_cast<std::size_t>(index)];
    }
    output.holdTimeSeconds = readBe16(parameters->value.data() + 6);
    return true;
}

std::vector<uint8_t> encodeParametersValue(const KValues& values) {
    std::vector<uint8_t> value(18, 0);
    for (int index = 0; index < 6; ++index) {
        value[static_cast<std::size_t>(index)] = values.k[static_cast<std::size_t>(index)];
    }
    writeBe16(value.data() + 6, values.holdTimeSeconds);
    // value[8..17] are the ten reserved octets, kept zero.
    return value;
}

std::vector<uint8_t> encodeParametersTlv(const KValues& values) {
    return encodeTlv(kTlvParameters, encodeParametersValue(values));
}

} // namespace eigrpsec

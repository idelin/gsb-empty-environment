#include "secoc/config.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace secoc {

namespace {

std::string trimCopy(const std::string& value) {
    const size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string toLowerAscii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

// Normalize a config key: lowercase, drop spaces/_/-.
std::string normalizeKey(const std::string& key) {
    std::string result;
    result.reserve(key.size());
    for (char ch : toLowerAscii(key)) {
        if (ch == ' ' || ch == '_' || ch == '-') {
            continue;
        }
        result.push_back(ch);
    }
    return result;
}

bool parseInteger(const std::string& token, uint64_t& value) {
    const std::string text = trimCopy(token);
    if (text.empty()) {
        return false;
    }
    try {
        size_t consumed = 0;
        if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
            value = std::stoull(text, &consumed, 16);
        } else {
            value = std::stoull(text, &consumed, 10);
        }
        return consumed == text.size();
    } catch (...) {
        return false;
    }
}

// Accepts section headers such as "[DataId 0x0100]", "[DataID=256]", "[DataId:418]".
bool extractDataIdFromHeader(const std::string& line, uint16_t& dataId) {
    std::string inner = line;
    if (!inner.empty() && inner.front() == '[') {
        inner.erase(0, 1);
    }
    if (!inner.empty() && inner.back() == ']') {
        inner.pop_back();
    }
    for (char& ch : inner) {
        if (ch == '=' || ch == ':' || ch == ']') {
            ch = ' ';
        }
    }
    std::istringstream stream(inner);
    std::string token;
    while (stream >> token) {
        uint64_t parsed = 0;
        if (parseInteger(token, parsed) && parsed <= 0xFFFFu) {
            dataId = static_cast<uint16_t>(parsed);
            return true;
        }
    }
    return false;
}

bool parseBoolean(const std::string& raw, bool& value) {
    const std::string text = toLowerAscii(trimCopy(raw));
    if (text == "1" || text == "true" || text == "on" || text == "yes" ||
        text == "enable" || text == "enabled") {
        value = true;
        return true;
    }
    if (text == "0" || text == "false" || text == "off" || text == "no" ||
        text == "disable" || text == "disabled") {
        value = false;
        return true;
    }
    return false;
}

bool parseBitOrderValue(const std::string& raw, BitOrder& order) {
    const std::string text = normalizeKey(raw);
    if (text == "bigendian" || text == "big" || text == "msb" || text == "msbfirst") {
        order = BitOrder::BigEndian;
        return true;
    }
    if (text == "littleendian" || text == "little" || text == "lsb" || text == "lsbfirst") {
        order = BitOrder::LittleEndian;
        return true;
    }
    return false;
}

bool applyKeyValue(const std::string& rawKey, const std::string& rawValue,
                   DataIdConfig& config, std::string& error) {
    const std::string key = normalizeKey(rawKey);
    const std::string value = trimCopy(rawValue);

    auto assignUnsigned = [&](unsigned& target, const char* fieldName) -> bool {
        uint64_t parsed = 0;
        if (!parseInteger(value, parsed) || parsed > 0xFFFFFFFFu) {
            error = std::string("invalid integer for ") + fieldName + ": '" + value + "'";
            return false;
        }
        target = static_cast<unsigned>(parsed);
        return true;
    };

    if (key == "dataid" || key == "dataidvalue") {
        uint64_t parsed = 0;
        if (!parseInteger(value, parsed) || parsed > 0xFFFFu) {
            error = "invalid DataId: '" + value + "'";
            return false;
        }
        config.dataId = static_cast<uint16_t>(parsed);
        return true;
    }
    if (key == "bitorder" || key == "bitendianness" || key == "endianness") {
        if (!parseBitOrderValue(value, config.bitOrder)) {
            error = "invalid BitOrder (expected BigEndian or LittleEndian): '" + value + "'";
            return false;
        }
        return true;
    }
    if (key == "payloadbits" || key == "securedpayloadbits" || key == "securedpayloadlength") {
        return assignUnsigned(config.payloadBits, "PayloadBits");
    }
    if (key == "authinfotxlength" || key == "authinfotxbits" || key == "authenticatorlength" ||
        key == "authinfolength") {
        return assignUnsigned(config.authInfoTxLength, "AuthInfoTxLength");
    }
    if (key == "freshnessvaluetxlength" || key == "freshnessvaluetxbits" ||
        key == "freshnessvaluetruncLength" || key == "fvtxlength" || key == "freshnesstxlenth") {
        return assignUnsigned(config.freshnessValueTxLength, "FreshnessValueTxLength");
    }
    if (key == "tripcounterbits" || key == "tripcounterlength" || key == "tripbits") {
        return assignUnsigned(config.tripCounterBits, "TripCounterBits");
    }
    if (key == "resetcounterbits" || key == "resetcounterlength" || key == "resetbits") {
        return assignUnsigned(config.resetCounterBits, "ResetCounterBits");
    }
    if (key == "messagecounterbits" || key == "messagecounterlength" || key == "messagebits" ||
        key == "msgcounterbits") {
        return assignUnsigned(config.messageCounterBits, "MessageCounterBits");
    }
    if (key == "verifyattempts" || key == "authenticationverifyattempts" || key == "verifyattempt") {
        return assignUnsigned(config.verifyAttempts, "VerifyAttempts");
    }
    if (key == "maxdelta" || key == "maxfreshnessvaluedelta" || key == "maxfvdelta" ||
        key == "backwardprobe") {
        return assignUnsigned(config.maxDelta, "MaxDelta");
    }
    if (key == "cmacfulllength" || key == "authinfofulllength" || key == "maclength" ||
        key == "cmaclength") {
        return assignUnsigned(config.cmacFullLength, "CmacFullLength");
    }
    if (key == "replaygate" || key == "replayprotection" || key == "monotoniccache") {
        if (!parseBoolean(value, config.replayGate)) {
            error = "invalid boolean for ReplayGate: '" + value + "'";
            return false;
        }
        return true;
    }

    error = "unknown configuration key: '" + rawKey + "'";
    return false;
}

} // namespace

bool DataIdConfig::validate(std::string& error) const {
    if (dataId > 0xFFFFu) {
        error = "DataId must fit in 16 bits";
        return false;
    }
    if (payloadBits > 512u) {
        error = "PayloadBits must not exceed 512 (64-byte CAN-FD frame)";
        return false;
    }
    if (authInfoTxLength == 0 || authInfoTxLength > 64u) {
        error = "AuthInfoTxLength must be in [1, 64] bits";
        return false;
    }
    if (freshnessValueTxLength == 0 || freshnessValueTxLength > 32u) {
        error = "FreshnessValueTxLength must be in [1, 32] bits";
        return false;
    }
    if (tripCounterBits == 0 || resetCounterBits == 0 || messageCounterBits == 0) {
        error = "Trip/Reset/Message Counter bit widths must all be nonzero";
        return false;
    }
    if (tripCounterBits + resetCounterBits + messageCounterBits != 64u) {
        error = "TripCounterBits + ResetCounterBits + MessageCounterBits must equal 64";
        return false;
    }
    if (freshnessValueTxLength > messageCounterBits) {
        error = "FreshnessValueTxLength must not exceed MessageCounterBits "
                "(truncated FV is the low part of the Message Counter)";
        return false;
    }
    if (totalLayoutBits() > 512u) {
        error = "configured bit layout exceeds 512 bits (64-byte CAN-FD frame)";
        return false;
    }
    if (verifyAttempts == 0) {
        error = "VerifyAttempts must be at least 1";
        return false;
    }
    if (maxDelta > 64u) {
        error = "MaxDelta must be in [0, 64]";
        return false;
    }
    if (cmacFullLength == 0 || cmacFullLength > 64u) {
        error = "CmacFullLength must be in [1, 64] bytes";
        return false;
    }
    if (static_cast<size_t>(cmacFullLength) * 8u < authInfoTxLength) {
        error = "CmacFullLength is shorter than AuthInfoTxLength";
        return false;
    }
    return true;
}

bool SecOcConfig::add(const DataIdConfig& config, std::string& error) {
    if (!config.validate(error)) {
        return false;
    }
    if (dataIds_.find(config.dataId) != dataIds_.end()) {
        error = "duplicate DataId configuration: 0x" +
                [&] { std::ostringstream out; out << std::hex << config.dataId; return out.str(); }();
        return false;
    }
    dataIds_.emplace(config.dataId, config);
    return true;
}

const DataIdConfig* SecOcConfig::find(uint16_t dataId) const {
    const auto it = dataIds_.find(dataId);
    return it == dataIds_.end() ? nullptr : &it->second;
}

bool parseSecOcConfigText(const std::string& text, SecOcConfig& config, std::string& error) {
    SecOcConfig parsed;
    DataIdConfig current;
    uint16_t currentId = 0;
    bool inSection = false;

    auto finalizeSection = [&](int lineNumber) -> bool {
        if (!inSection) {
            return true;
        }
        current.dataId = currentId;
        std::string validationError;
        if (!parsed.add(current, validationError)) {
            error = "line " + std::to_string(lineNumber) + ": " + validationError;
            return false;
        }
        return true;
    };

    std::istringstream input(text);
    std::string rawLine;
    int lineNumber = 0;
    while (std::getline(input, rawLine)) {
        ++lineNumber;
        std::string line = trimCopy(rawLine);
        // Strip inline comments. The config grammar has no quoted values and
        // no '#'/';' characters inside keys or numbers.
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '#' || line[i] == ';') {
                line = trimCopy(line.substr(0, i));
                break;
            }
        }
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        if (line.size() >= 2 && line[0] == '/' && line[1] == '/') {
            continue;
        }

        if (line.front() == '[') {
            if (line.back() != ']') {
                error = "line " + std::to_string(lineNumber) + ": malformed section header";
                return false;
            }
            if (!finalizeSection(lineNumber)) {
                return false;
            }
            uint16_t id = 0;
            if (!extractDataIdFromHeader(line, id)) {
                error = "line " + std::to_string(lineNumber) +
                        ": section header must contain a 16-bit DataId, e.g. [DataId 0x0100]";
                return false;
            }
            current = DataIdConfig{};
            currentId = id;
            inSection = true;
            continue;
        }

        const size_t separator = line.find_first_of("=:");
        if (separator == std::string::npos) {
            error = "line " + std::to_string(lineNumber) + ": expected 'key = value'";
            return false;
        }
        const std::string key = trimCopy(line.substr(0, separator));
        const std::string value = trimCopy(line.substr(separator + 1));
        if (!inSection) {
            error = "line " + std::to_string(lineNumber) +
                    ": key-value pair outside of a [DataId ...] section";
            return false;
        }
        std::string keyError;
        if (!applyKeyValue(key, value, current, keyError)) {
            error = "line " + std::to_string(lineNumber) + ": " + keyError;
            return false;
        }
        if (normalizeKey(key) == "dataid") {
            currentId = current.dataId;
        }
    }

    if (!finalizeSection(lineNumber)) {
        return false;
    }
    if (parsed.size() == 0) {
        error = "configuration contains no [DataId ...] sections";
        return false;
    }
    config = std::move(parsed);
    return true;
}

bool SecOcConfig::loadString(const std::string& text, std::string& error) {
    return parseSecOcConfigText(text, *this, error);
}

bool SecOcConfig::loadFile(const std::string& path, std::string& error) {
    std::ifstream file(path);
    if (!file.good()) {
        error = "cannot open config file: " + path;
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (!file.good() && !file.eof()) {
        error = "failed reading config file: " + path;
        return false;
    }
    return loadString(buffer.str(), error);
}

} // namespace secoc

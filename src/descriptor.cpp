#include "vmdk_audit/vmdk_audit.hpp"

#include <cctype>
#include <cstdlib>

namespace vmdk_audit {

namespace {

std::string toLowerAscii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

bool isHexDigit(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
           (ch >= 'A' && ch <= 'F');
}

} // namespace

const DescriptorField* ParsedDescriptor::find(const std::string& key) const {
    const std::string wanted = toLowerAscii(key);
    for (const DescriptorField& field : fields) {
        if (toLowerAscii(field.key) == wanted) {
            return &field;
        }
    }
    return nullptr;
}

ParsedDescriptor parseDescriptor(const uint8_t* data, std::size_t length) {
    ParsedDescriptor result;
    if (data == nullptr || length == 0) {
        return result;
    }

    std::size_t index = 0;
    while (index < length) {
        // Embedded descriptors are NUL-padded after the text.
        if (data[index] == 0) {
            break;
        }

        const std::size_t lineStart = index;
        while (index < length && data[index] != '\n' && data[index] != '\r' &&
               data[index] != 0) {
            ++index;
        }
        const std::size_t lineEnd = index;
        if (index < length && data[index] == '\r') {
            ++index;
        }
        if (index < length && data[index] == '\n') {
            ++index;
        }

        std::size_t equals = lineStart;
        while (equals < lineEnd && data[equals] != '=') {
            ++equals;
        }
        if (equals == lineEnd) {
            continue; // comment line or malformed line without '='
        }

        std::size_t keyEnd = equals;
        while (keyEnd > lineStart &&
               (data[keyEnd - 1] == ' ' || data[keyEnd - 1] == '\t')) {
            --keyEnd;
        }
        const std::string key(reinterpret_cast<const char*>(data + lineStart),
                              keyEnd - lineStart);

        std::size_t valueStart = equals + 1;
        while (valueStart < lineEnd &&
               (data[valueStart] == ' ' || data[valueStart] == '\t')) {
            ++valueStart;
        }
        std::size_t valueEnd = lineEnd;
        while (valueEnd > valueStart &&
               (data[valueEnd - 1] == ' ' || data[valueEnd - 1] == '\t' ||
                data[valueEnd - 1] == '\r')) {
            --valueEnd;
        }

        DescriptorField field;
        field.key = key;
        if (valueStart < valueEnd && data[valueStart] == '"') {
            std::size_t quoteEnd = valueStart + 1;
            while (quoteEnd < valueEnd && data[quoteEnd] != '"') {
                ++quoteEnd;
            }
            if (quoteEnd < valueEnd) {
                field.valueOffset = valueStart + 1;
                field.value.assign(
                    reinterpret_cast<const char*>(data + valueStart + 1),
                    quoteEnd - (valueStart + 1));
            } else {
                field.valueOffset = valueStart;
                field.value.assign(reinterpret_cast<const char*>(data + valueStart),
                                   valueEnd - valueStart);
            }
        } else {
            field.valueOffset = valueStart;
            field.value.assign(reinterpret_cast<const char*>(data + valueStart),
                               valueEnd - valueStart);
        }
        result.fields.push_back(std::move(field));
    }
    return result;
}

ParsedDescriptor parseDescriptor(const std::vector<uint8_t>& bytes) {
    return parseDescriptor(bytes.data(), bytes.size());
}

// Parse an 8-hex-digit CID (with optional 0x prefix) into a uint32.
bool parseCidValue(const std::string& text, uint32_t& value) {
    std::string trimmed;
    trimmed.reserve(text.size());
    for (char ch : text) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            trimmed.push_back(ch);
        }
    }
    if (trimmed.size() >= 2 && trimmed[0] == '0' &&
        (trimmed[1] == 'x' || trimmed[1] == 'X')) {
        trimmed.erase(0, 2);
    }
    if (trimmed.empty() || trimmed.size() > 8) {
        return false;
    }
    uint64_t accumulated = 0;
    for (char ch : trimmed) {
        if (!isHexDigit(ch)) {
            return false;
        }
        const unsigned digit = static_cast<unsigned>(
            ch <= '9' ? ch - '0'
                       : (ch >= 'a' ? ch - 'a' + 10 : ch - 'A' + 10));
        accumulated = (accumulated << 4) | digit;
        if (accumulated > UINT32_MAX) {
            return false;
        }
    }
    value = static_cast<uint32_t>(accumulated);
    return true;
}

// Detect path traversal sequences in a parentFileNameHint. Returns the offset
// (relative to the hint value) of the first offending path segment.
bool detectPathTraversal(const std::string& hint, std::size_t& hitOffset) {
    if (hint.empty()) {
        return false;
    }

    std::size_t segmentStart = 0;
    while (segmentStart <= hint.size()) {
        std::size_t segmentEnd = segmentStart;
        while (segmentEnd < hint.size() && hint[segmentEnd] != '/' &&
               hint[segmentEnd] != '\\') {
            ++segmentEnd;
        }
        const std::string segment = hint.substr(segmentStart, segmentEnd - segmentStart);

        if (segment == "..") {
            hitOffset = segmentStart;
            return true;
        }

        // URL/percent-encoded traversal variants such as %2e%2e or %2E%2E.
        std::string lower = toLowerAscii(segment);
        const std::size_t encoded = lower.find("%2e%2e");
        if (encoded != std::string::npos) {
            hitOffset = segmentStart + encoded;
            return true;
        }

        if (segmentEnd == hint.size()) {
            break;
        }
        segmentStart = segmentEnd + 1;
    }
    return false;
}

} // namespace vmdk_audit

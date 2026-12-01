#include "seccomp_verifier/seccomp_bpf.hpp"

namespace seccomp_verifier {

namespace {

Finding makeParseFinding(FindingCode code, Severity severity,
                         const std::string &message) {
    Finding finding;
    finding.code = code;
    finding.severity = severity;
    finding.codeName = findingCodeName(code);
    finding.message = message;
    return finding;
}

} // namespace

ParseResult parseRawFilter(const std::uint8_t *data, std::size_t size) {
    ParseResult result;
    if (data == nullptr || size == 0) {
        result.parseFindings.push_back(
            makeParseFinding(FindingCode::InputTooShort, Severity::Error,
                             "raw filter blob is empty; expected at least one "
                             "8-byte struct sock_filter record"));
        return result;
    }

    const std::size_t recordCount = size / kSockFilterSize;
    const std::size_t trailing = size % kSockFilterSize;
    result.instructions.reserve(recordCount);

    for (std::size_t i = 0; i < recordCount; ++i) {
        const std::size_t base = i * kSockFilterSize;
        SockFilter ins;
        ins.code = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data[base]) |
            (static_cast<std::uint16_t>(data[base + 1]) << 8));
        ins.jt = data[base + 2];
        ins.jf = data[base + 3];
        ins.k = static_cast<std::uint32_t>(data[base + 4]) |
                (static_cast<std::uint32_t>(data[base + 5]) << 8) |
                (static_cast<std::uint32_t>(data[base + 6]) << 16) |
                (static_cast<std::uint32_t>(data[base + 7]) << 24);
        result.instructions.push_back(ins);
    }

    if (trailing != 0) {
        Finding finding = makeParseFinding(
            FindingCode::TrailingBytes, Severity::Error,
            "raw filter length " + std::to_string(size) +
                " is not a multiple of 8; " + std::to_string(trailing) +
                " trailing byte(s) do not form a struct sock_filter record");
        finding.instructionIndex = recordCount;
        result.parseFindings.push_back(finding);
    }
    return result;
}

ParseResult parseRawFilter(const std::vector<std::uint8_t> &bytes) {
    return parseRawFilter(bytes.empty() ? nullptr : bytes.data(), bytes.size());
}

} // namespace seccomp_verifier

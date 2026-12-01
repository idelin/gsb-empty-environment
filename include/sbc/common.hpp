#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace sbc {

// Severity of a security finding. Only Error findings cause a verdict of
// REJECT; Warning/Info are reported for operator visibility.
enum class Severity { Error, Warning, Info };

struct Finding {
    std::string code;
    std::string message;
    Severity severity = Severity::Error;
    std::string header;
    std::size_t offset = 0;

    bool isError() const noexcept { return severity == Severity::Error; }
};

void addFinding(std::vector<Finding>& out, std::string code, std::string message,
               Severity severity = Severity::Error, std::string header = {},
               std::size_t offset = 0);

bool hasError(const std::vector<Finding>& findings);
const Finding* findCode(const std::vector<Finding>& findings, std::string_view code);

// ASCII-only case folding for protocol tokens / header names.
std::string toLowerAscii(std::string_view text);
bool iequalsAscii(std::string_view a, std::string_view b);
bool startsWithAscii(std::string_view text, std::string_view prefix);
bool endsWithAscii(std::string_view text, std::string_view suffix);

// Trim spaces and horizontal tabs (SIP OWS) from both ends.
std::string trimOws(std::string_view text);
// Trim only leading spaces/tabs.
std::string trimLeftOws(std::string_view text);

// RFC token character check (RFC 3261 / RFC 7230 token rule).
bool isTokenChar(char c);
bool isWsp(char c);
bool isControlChar(char c);
bool isHexDigit(char c);

// Strict unsigned decimal parse: non-empty and every character is a digit.
// Returns false on overflow.
bool parseDecimalU(std::string_view text, unsigned long long& value);

// Parse a strict dotted-quad IPv4 literal. Leading-zero octets are rejected to
// avoid octal/decimal ambiguity.
bool parseIpv4Literal(std::string_view host, int octets[4]);

// Classify an IPv4 address as intranet/reserved (RFC 1918, loopback, link
// local, CGNAT, multicast, documentation ranges, ...).
bool isReservedIpv4(int a, int b, int c, int d);

// Classify a URI/connection host. Accepts bare IPv4, bare IPv6 (with or
// without brackets) and simple hostnames such as "localhost". Public domain
// names are reported as non-reserved (no DNS lookups are performed).
bool isReservedHost(std::string_view host);

// Lowercase hex digest normalisation (strips ':' and whitespace, lowercases).
std::string normalizeHexDigest(std::string_view raw);

} // namespace sbc

#include "sbc/sip.hpp"

#include <climits>
#include <utility>

namespace sbc {

namespace {

const std::map<std::string, std::string>& compactHeaderMap() {
    static const std::map<std::string, std::string> map = {
        {"f", "From"},
        {"t", "To"},
        {"i", "Call-ID"},
        {"m", "Contact"},
        {"v", "Via"},
        {"l", "Content-Length"},
        {"s", "Subject"},
        {"k", "Supported"},
        {"c", "Content-Type"},
        {"e", "Error-Info"},
        {"u", "Allow"},
        {"r", "Refer-To"},
        {"o", "Event"},
    };
    return map;
}

const std::map<std::string, std::string>& canonicalHeaderMap() {
    static const std::map<std::string, std::string> map = {
        {"allow", "Allow"},
        {"allow-events", "Allow-Events"},
        {"authorization", "Authorization"},
        {"call-id", "Call-ID"},
        {"contact", "Contact"},
        {"content-disposition", "Content-Disposition"},
        {"content-encoding", "Content-Encoding"},
        {"content-language", "Content-Language"},
        {"content-length", "Content-Length"},
        {"content-type", "Content-Type"},
        {"cseq", "CSeq"},
        {"date", "Date"},
        {"error-info", "Error-Info"},
        {"event", "Event"},
        {"expires", "Expires"},
        {"from", "From"},
        {"max-forwards", "Max-Forwards"},
        {"mime-version", "MIME-Version"},
        {"min-expires", "Min-Expires"},
        {"min-se", "Min-SE"},
        {"organization", "Organization"},
        {"priority", "Priority"},
        {"proxy-authenticate", "Proxy-Authenticate"},
        {"proxy-authorization", "Proxy-Authorization"},
        {"proxy-require", "Proxy-Require"},
        {"reason", "Reason"},
        {"record-route", "Record-Route"},
        {"referred-by", "Referred-By"},
        {"refer-to", "Refer-To"},
        {"require", "Require"},
        {"route", "Route"},
        {"server", "Server"},
        {"session-expires", "Session-Expires"},
        {"subject", "Subject"},
        {"subscription-state", "Subscription-State"},
        {"supported", "Supported"},
        {"to", "To"},
        {"user-agent", "User-Agent"},
        {"via", "Via"},
        {"warning", "Warning"},
        {"www-authenticate", "WWW-Authenticate"},
    };
    return map;
}

// Read one line starting at `from`. Returns the line content without its line
// ending and the length of the terminator (0 when the buffer ends mid-line).
std::string_view readLine(std::string_view data, std::size_t from,
                          std::size_t& terminatorLength) {
    const std::size_t lf = data.find('\n', from);
    if (lf == std::string_view::npos) {
        terminatorLength = 0;
        return data.substr(from);
    }
    std::size_t contentEnd = lf;
    std::size_t termLen = 1;
    if (lf > from && data[lf - 1] == '\r') {
        contentEnd = lf - 1;
        termLen = 2;
    }
    terminatorLength = termLen;
    return data.substr(from, contentEnd - from);
}

void parseStartLine(std::string_view line, SipMessage& message) {
    message.startLine = std::string(line);
    message.startLineValid = false;

    for (char c : line) {
        if (isControlChar(c)) {
            addFinding(message.findings, "SIP_START_LINE_CONTROL_CHAR",
                       "Start line contains a control character", Severity::Error,
                       {}, 0);
            return;
        }
    }

    const std::size_t firstSpace = line.find(' ');
    if (firstSpace == std::string_view::npos || firstSpace == 0) {
        addFinding(message.findings, "SIP_BAD_START_LINE",
                   "Start line is missing SP delimiters", Severity::Error, {}, 0);
        return;
    }

    const std::string firstToken(line.substr(0, firstSpace));
    const std::size_t secondSpace = line.find(' ', firstSpace + 1);
    if (secondSpace == std::string_view::npos || secondSpace == firstSpace + 1) {
        addFinding(message.findings, "SIP_BAD_START_LINE",
                   "Start line must be '<request-line|status-line>' with three "
                   "space-separated components",
                   Severity::Error, {}, 0);
        return;
    }

    const std::string secondToken(
        line.substr(firstSpace + 1, secondSpace - firstSpace - 1));
    const std::string thirdToken(line.substr(secondSpace + 1));

    if (thirdToken.empty()) {
        addFinding(message.findings, "SIP_BAD_START_LINE",
                   "Start line has an empty final component", Severity::Error, {}, 0);
        return;
    }

    const bool looksLikeStatusLine =
        firstToken.size() >= 4 && iequalsAscii(firstToken.substr(0, 4), "SIP/") &&
        firstToken.find('/') != std::string::npos;

    if (looksLikeStatusLine) {
        message.isRequest = false;
        message.version = firstToken;
        message.reasonPhrase = thirdToken;
        if (secondToken.size() != 3 || secondToken[0] < '0' ||
            secondToken[0] > '9' || secondToken[1] < '0' ||
            secondToken[1] > '9' || secondToken[2] < '0' ||
            secondToken[2] > '9') {
            addFinding(message.findings, "SIP_BAD_STATUS_CODE",
                       "Response status code must be exactly three digits: '" +
                           secondToken + "'",
                       Severity::Error, {}, 0);
            return;
        }
        const int code = (secondToken[0] - '0') * 100 +
                         (secondToken[1] - '0') * 10 + (secondToken[2] - '0');
        if (code < 100 || code > 699) {
            addFinding(message.findings, "SIP_BAD_STATUS_CODE",
                       "Response status code out of range 100-699: " + secondToken,
                       Severity::Error, {}, 0);
            return;
        }
        message.statusCode = code;
        message.startLineValid = true;
        return;
    }

    message.isRequest = true;
    message.method = firstToken;
    message.requestUri = secondToken;
    message.version = thirdToken;

    for (char c : firstToken) {
        if (!isTokenChar(c)) {
            addFinding(message.findings, "SIP_BAD_METHOD",
                       "Request method contains invalid token character: '" +
                           firstToken + "'",
                       Severity::Error, {}, 0);
            return;
        }
    }
    for (char c : thirdToken) {
        if (isWsp(c) || isControlChar(c)) {
            addFinding(message.findings, "SIP_BAD_START_LINE",
                       "SIP version component must be a single token",
                       Severity::Error, {}, 0);
            return;
        }
    }
    if (secondToken.empty()) {
        addFinding(message.findings, "SIP_BAD_REQUEST_URI",
                   "Request-URI is empty", Severity::Error, {}, 0);
        return;
    }
    message.startLineValid = true;
}

void parseHeaderLine(std::string_view line, std::size_t lineOffset,
                     SipMessage& message) {
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
        addFinding(message.findings, "SIP_HEADER_MALFORMED",
                   "Header field without ':' separator: '" +
                       std::string(line.substr(0, line.size() > 64 ? 64 : line.size())) +
                       "'",
                   Severity::Error, {}, lineOffset);
        Header header;
        header.name = std::string(line);
        header.canonical = toLowerAscii(header.name);
        header.offset = lineOffset;
        message.headers.push_back(std::move(header));
        return;
    }

    const std::string name(line.substr(0, colon));
    const std::string value = trimOws(line.substr(colon + 1));

    bool nameValid = !name.empty();
    for (char c : name) {
        if (!isTokenChar(c)) {
            nameValid = false;
            break;
        }
    }
    if (!nameValid) {
        addFinding(message.findings, "SIP_HEADER_NAME_INVALID",
                   "Header name contains whitespace, control or other illegal "
                   "character: '" + name + "'",
                   Severity::Error, name, lineOffset);
    }

    for (char c : value) {
        if (isControlChar(c) && c != '\t') {
            addFinding(message.findings, "SIP_HEADER_VALUE_CONTROL_CHAR",
                       "Header value for '" + name + "' contains a control character",
                       Severity::Error, name, lineOffset);
            break;
        }
    }

    Header header;
    header.name = name;
    header.canonical = normalizeHeaderName(name);
    header.value = value;
    header.offset = lineOffset;
    message.headers.push_back(std::move(header));
}

bool hostAllowedByList(std::string_view host,
                       const std::vector<std::string>& allowlist) {
    const std::string lowerHost = toLowerAscii(host);
    for (const std::string& entry : allowlist) {
        const std::string lowerEntry = toLowerAscii(trimOws(entry));
        if (lowerEntry.empty()) {
            continue;
        }
        if (lowerHost == lowerEntry ||
            (lowerHost.size() > lowerEntry.size() + 1 &&
             endsWithAscii(lowerHost, "." + lowerEntry))) {
            return true;
        }
    }
    return false;
}

std::string extractParameter(std::string_view params, std::string_view wantedName) {
    std::size_t start = 0;
    while (start <= params.size()) {
        std::size_t semi = params.find(';', start);
        std::string_view segment =
            semi == std::string_view::npos ? params.substr(start)
                                           : params.substr(start, semi - start);
        const std::size_t eq = segment.find('=');
        if (eq != std::string_view::npos) {
            const std::string name = trimOws(segment.substr(0, eq));
            if (iequalsAscii(name, wantedName)) {
                return trimOws(segment.substr(eq + 1));
            }
        }
        if (semi == std::string_view::npos) {
            break;
        }
        start = semi + 1;
    }
    return {};
}

void checkRedirectTargets(const SipMessage& message, std::string_view canonicalName,
                          bool blockPrivate,
                          const std::vector<std::string>& allowlist,
                          std::vector<Finding>& out) {
    const char* privateCode = canonicalName == "Contact"
                                  ? "SIP_CONTACT_PRIVATE_TARGET"
                                  : "SIP_RECORD_ROUTE_PRIVATE_TARGET";
    const char* crossCode = canonicalName == "Contact"
                                ? "SIP_CONTACT_CROSS_ORIGIN"
                                : "SIP_RECORD_ROUTE_CROSS_ORIGIN";
    const char* label = canonicalName == "Contact" ? "Contact" : "Record-Route";

    for (const Header& header : message.headers) {
        if (header.canonical != canonicalName) {
            continue;
        }
        const std::vector<std::string> hosts = extractUriHosts(header.value);
        for (const std::string& host : hosts) {
            if (blockPrivate && isReservedHost(host)) {
                addFinding(out, privateCode,
                           std::string(label) + " points at intranet/reserved "
                           "address '" + host + "'; blocked to prevent SSRF and "
                           "call hijacking",
                           Severity::Error, std::string(canonicalName),
                           header.offset);
            }
            if (!allowlist.empty() && !hostAllowedByList(host, allowlist)) {
                addFinding(out, crossCode,
                           std::string(label) + " target host '" + host +
                               "' is outside the configured redirect allowlist "
                               "(cross-source redirect)",
                           Severity::Error, std::string(canonicalName),
                           header.offset);
            }
        }
    }
}

void auditSdpBody(const SipMessage& message, const SipPolicy& policy,
                   std::vector<Finding>& out) {
    const Header* contentType = findHeader(message, "Content-Type");
    bool sdpIndicated = false;
    if (contentType != nullptr) {
        std::string base = contentType->value;
        const std::size_t semi = base.find(';');
        if (semi != std::string::npos) {
            base = base.substr(0, semi);
        }
        sdpIndicated = iequalsAscii(trimOws(base), "application/sdp");
    } else {
        const std::string trimmedBody = trimOws(message.body);
        sdpIndicated = startsWithAscii(trimmedBody, "v=0");
    }
    if (!sdpIndicated || message.body.empty()) {
        return;
    }
    std::vector<Finding> sdpFindings = auditSdpBytes(message.body, policy.sdp);
    for (Finding& finding : sdpFindings) {
        out.push_back(std::move(finding));
    }
}

} // namespace

std::string normalizeHeaderName(std::string_view name) {
    const std::string lower = toLowerAscii(name);
    const auto compact = compactHeaderMap().find(lower);
    if (compact != compactHeaderMap().end()) {
        return compact->second;
    }
    const auto canonical = canonicalHeaderMap().find(lower);
    if (canonical != canonicalHeaderMap().end()) {
        return canonical->second;
    }
    return lower;
}

const Header* findHeader(const SipMessage& message, std::string_view canonical) {
    for (const Header& header : message.headers) {
        if (header.canonical == canonical) {
            return &header;
        }
    }
    return nullptr;
}

bool parseCSeqValue(std::string_view value, long long& number,
                    std::string& method) {
    const std::string trimmed = trimOws(value);
    const std::size_t firstWsp = trimmed.find_first_of(" \t");
    if (firstWsp == std::string::npos || firstWsp == 0) {
        return false;
    }
    const std::string numberToken = trimmed.substr(0, firstWsp);
    method = trimOws(trimmed.substr(firstWsp));
    unsigned long long parsed = 0;
    if (!parseDecimalU(numberToken, parsed) || parsed > static_cast<unsigned long long>(LLONG_MAX)) {
        return false;
    }
    if (method.empty()) {
        return false;
    }
    for (char c : method) {
        if (!isTokenChar(c)) {
            return false;
        }
    }
    number = static_cast<long long>(parsed);
    return true;
}

std::string extractTopViaBranch(std::string_view viaValue) {
    const std::size_t comma = viaValue.find(',');
    const std::string_view top =
        comma == std::string_view::npos ? viaValue : viaValue.substr(0, comma);
    return extractParameter(top, "branch");
}

std::vector<std::string> extractUriHosts(std::string_view headerValue) {
    std::vector<std::string> hosts;
    const std::string_view text = headerValue;

    std::size_t i = 0;
    while (i + 4 <= text.size()) {
        const char c0 = text[i];
        const bool sipPrefix =
            (c0 == 's' || c0 == 'S') &&
            (text[i + 1] == 'i' || text[i + 1] == 'I') &&
            (text[i + 2] == 'p' || text[i + 2] == 'P');
        if (!sipPrefix) {
            ++i;
            continue;
        }
        std::size_t colonPos = std::string_view::npos;
        if (text[i + 3] == ':') {
            colonPos = i + 3;
        } else if (i + 4 < text.size() &&
                   (text[i + 3] == 's' || text[i + 3] == 'S') &&
                   text[i + 4] == ':') {
            colonPos = i + 4;
        }
        if (colonPos == std::string_view::npos) {
            ++i;
            continue;
        }

        std::size_t p = colonPos + 1;
        if (p + 1 < text.size() && text[p] == '/' && text[p + 1] == '/') {
            p += 2;
        }

        std::size_t uriEnd = p;
        while (uriEnd < text.size()) {
            const char c = text[uriEnd];
            if (c == ';' || c == '?' || c == '>' || c == '<' || c == '"' ||
                c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                break;
            }
            ++uriEnd;
        }

        std::size_t atPos = std::string_view::npos;
        for (std::size_t k = p; k < uriEnd; ++k) {
            if (text[k] == '@') {
                atPos = k;
            }
        }
        std::size_t hostStart = (atPos == std::string_view::npos) ? p : atPos + 1;

        std::string host;
        if (hostStart < uriEnd && text[hostStart] == '[') {
            const std::size_t bracketEnd = text.find(']', hostStart + 1);
            if (bracketEnd != std::string_view::npos && bracketEnd < uriEnd) {
                host = std::string(text.substr(hostStart + 1, bracketEnd - hostStart - 1));
            }
        } else {
            std::size_t hostEnd = hostStart;
            while (hostEnd < uriEnd && text[hostEnd] != ':') {
                ++hostEnd;
            }
            if (hostEnd > hostStart) {
                host = std::string(text.substr(hostStart, hostEnd - hostStart));
            }
        }
        if (!host.empty()) {
            hosts.push_back(std::move(host));
        }
        i = uriEnd > i ? uriEnd : colonPos + 1;
    }
    return hosts;
}

Frame frameSipMessage(std::string_view data) {
    Frame frame;
    SipMessage& message = frame.message;

    std::size_t pos = 0;
    bool firstLine = true;
    bool terminatorFound = false;
    std::size_t headerEnd = 0;

    while (pos <= data.size()) {
        if (pos >= data.size()) {
            break;
        }
        std::size_t termLen = 0;
        const std::string_view line = readLine(data, pos, termLen);
        const std::size_t lineStart = pos;
        const std::size_t lineEnd = pos + line.size() + termLen;

        if (firstLine) {
            parseStartLine(line, message);
            firstLine = false;
            pos = lineEnd;
            continue;
        }

        if (line.empty()) {
            terminatorFound = true;
            headerEnd = lineEnd;
            break;
        }

        if (isWsp(line[0]) && !message.headers.empty()) {
            Header& previous = message.headers.back();
            const std::string continuation = trimLeftOws(line);
            if (!continuation.empty()) {
                if (!previous.value.empty() && previous.value.back() != ' ') {
                    previous.value.push_back(' ');
                }
                previous.value += continuation;
            }
            pos = lineEnd;
            continue;
        }

        parseHeaderLine(line, lineStart, message);
        pos = lineEnd;
    }

    // Content-Length normalization and duplicate/conflict detection.
    std::vector<const Header*> lengthHeaders;
    for (const Header& header : message.headers) {
        if (header.canonical == "Content-Length") {
            lengthHeaders.push_back(&header);
        }
    }

    unsigned long long declaredLength = 0;
    if (!lengthHeaders.empty()) {
        frame.contentLengthPresent = true;
        unsigned long long firstValue = 0;
        bool firstParsed = parseDecimalU(lengthHeaders[0]->value, firstValue);
        if (firstParsed) {
            declaredLength = firstValue;
        }

        for (std::size_t i = 0; i < lengthHeaders.size(); ++i) {
            const Header* header = lengthHeaders[i];
            unsigned long long value = 0;
            const bool parsed = parseDecimalU(header->value, value);
            if (!parsed) {
                addFinding(message.findings, "SIP_CONTENT_LENGTH_INVALID",
                           "Content-Length value is not a strict decimal integer: '" +
                               header->value + "'",
                           Severity::Error, "Content-Length", header->offset);
                continue;
            }
            if (i == 0) {
                continue;
            }
            if (firstParsed && value == firstValue) {
                addFinding(message.findings, "SIP_DUPLICATE_CONTENT_LENGTH",
                           "Multiple Content-Length header fields present "
                           "(including compact 'l' form) with identical value " +
                               std::to_string(value) +
                               "; ambiguous framing is rejected",
                           Severity::Error, "Content-Length", header->offset);
            } else {
                addFinding(message.findings, "SIP_CONFLICTING_CONTENT_LENGTH",
                           "Conflicting Content-Length values across long/short "
                           "header forms ('" + lengthHeaders[0]->name + ": " +
                               lengthHeaders[0]->value + "' vs '" + header->name +
                               ": " + header->value +
                               "'); request-smuggling framing ambiguity",
                           Severity::Error, "Content-Length", header->offset);
            }
        }
        frame.contentLength = declaredLength;
    }

    if (!terminatorFound) {
        frame.needMore = true;
        frame.complete = false;
        return frame;
    }

    message.headerEnd = headerEnd;
    const unsigned long long availableBody =
        static_cast<unsigned long long>(data.size() - headerEnd);
    if (declaredLength > availableBody) {
        frame.needMore = true;
        frame.complete = false;
        return frame;
    }

    message.body = std::string(
        data.substr(headerEnd, static_cast<std::size_t>(declaredLength)));
    frame.contentLength = declaredLength;
    frame.consumed = headerEnd + static_cast<std::size_t>(declaredLength);
    frame.complete = true;
    frame.needMore = false;
    return frame;
}

std::vector<Finding> auditSipMessage(const SipMessage& message,
                                     const SipPolicy& policy) {
    std::vector<Finding> findings = message.findings;

    if (policy.enforceVersion && !iequalsAscii(message.version, "SIP/2.0")) {
        addFinding(findings, "SIP_VERSION_UNSUPPORTED",
                   "Unsupported SIP version '" + message.version +
                       "'; only SIP/2.0 is accepted",
                   Severity::Error, {}, 0);
    }

    const Header* via = findHeader(message, "Via");
    if (policy.enforceViaBranchMagic) {
        if (via == nullptr) {
            addFinding(findings, "SIP_MISSING_HEADER",
                       "Mandatory Via header is absent", Severity::Error, "Via");
        } else {
            if (!startsWithAscii(via->value, "SIP/2.0/")) {
                addFinding(findings, "SIP_VIA_MALFORMED",
                           "Topmost Via does not start with 'SIP/2.0/<transport>': '" +
                               via->value.substr(0, via->value.size() > 48 ? 48 : via->value.size()) +
                               "'",
                           Severity::Error, "Via", via->offset);
            }
            const std::string branch = extractTopViaBranch(via->value);
            if (branch.empty()) {
                addFinding(findings, "SIP_VIA_BRANCH_MISSING",
                           "Topmost Via has no branch parameter", Severity::Error,
                           "Via", via->offset);
            } else if (branch.size() < 7 ||
                       branch.compare(0, 7, "z9hG4bK") != 0) {
                addFinding(findings, "SIP_VIA_BRANCH_BAD_MAGIC",
                           "Topmost Via branch '" + branch +
                               "' must begin with the RFC 3261 magic cookie z9hG4bK",
                           Severity::Error, "Via", via->offset);
            }
        }
    } else if (via != nullptr) {
        // Still validate structure when magic enforcement is disabled.
        const std::string branch = extractTopViaBranch(via->value);
        if (!branch.empty() && branch.size() >= 7 &&
            branch.compare(0, 7, "z9hG4bK") != 0) {
            addFinding(findings, "SIP_VIA_BRANCH_BAD_MAGIC",
                       "Topmost Via branch '" + branch + "' does not use z9hG4bK",
                       Severity::Warning, "Via", via->offset);
        }
    }

    const Header* cseq = findHeader(message, "CSeq");
    long long cseqNumber = 0;
    std::string cseqMethod;
    if (cseq != nullptr) {
        if (!parseCSeqValue(cseq->value, cseqNumber, cseqMethod)) {
            addFinding(findings, "SIP_CSEQ_MALFORMED",
                       "CSeq value must be '<decimal-number> <method>': '" +
                           cseq->value + "'",
                       Severity::Error, "CSeq", cseq->offset);
        } else if (message.isRequest && policy.enforceCSeqMethod &&
                   cseqMethod != message.method) {
            addFinding(findings, "SIP_CSEQ_METHOD_MISMATCH",
                       "CSeq method '" + cseqMethod +
                           "' does not match request line method '" + message.method + "'",
                       Severity::Error, "CSeq", cseq->offset);
        }
    } else if (message.isRequest && policy.requireCoreHeaders) {
        addFinding(findings, "SIP_MISSING_HEADER",
                   "Mandatory CSeq header is absent", Severity::Error, "CSeq");
    }

    if (message.isRequest) {
        if (policy.requireCoreHeaders) {
            static const char* required[] = {"From", "To", "Call-ID",
                                             "Max-Forwards"};
            for (const char* name : required) {
                if (findHeader(message, name) == nullptr) {
                    addFinding(findings, "SIP_MISSING_HEADER",
                               std::string("Mandatory request header '") + name +
                                   "' is absent",
                               Severity::Error, name);
                }
            }
        }

        if (policy.enforceRequestUriScheme) {
            const std::string& uri = message.requestUri;
            const std::size_t colon = uri.find(':');
            const bool starUri = uri == "*";
            std::string scheme;
            if (colon != std::string::npos) {
                scheme = toLowerAscii(uri.substr(0, colon));
            }
            if (!starUri && scheme != "sip" && scheme != "sips" &&
                scheme != "tel") {
                addFinding(findings, "SIP_BAD_REQUEST_URI",
                           "Request-URI scheme '" + scheme +
                               "' is not an accepted SIP/TEL URI",
                           Severity::Error, {}, 0);
            }
        }

        const Header* maxForwards = findHeader(message, "Max-Forwards");
        if (maxForwards != nullptr) {
            unsigned long long mf = 0;
            if (!parseDecimalU(maxForwards->value, mf)) {
                addFinding(findings, "SIP_MAX_FORWARDS_INVALID",
                           "Max-Forwards must be a non-negative decimal integer: '" +
                               maxForwards->value + "'",
                           Severity::Error, "Max-Forwards", maxForwards->offset);
            } else if (mf == 0) {
                addFinding(findings, "SIP_MAX_FORWARDS_ZERO",
                           "Max-Forwards has reached zero; the request must not be "
                           "forwarded",
                           Severity::Error, "Max-Forwards", maxForwards->offset);
            } else if (mf > 255) {
                addFinding(findings, "SIP_MAX_FORWARDS_OUT_OF_RANGE",
                           "Max-Forwards value " + std::to_string(mf) +
                               " exceeds the conventional 0-255 range",
                           Severity::Warning, "Max-Forwards", maxForwards->offset);
            }
        }
    }

    if (policy.blockPrivateContact || !policy.contactHostAllowlist.empty()) {
        checkRedirectTargets(message, "Contact", policy.blockPrivateContact,
                             policy.contactHostAllowlist, findings);
    }
    if (policy.blockPrivateRecordRoute || !policy.contactHostAllowlist.empty()) {
        checkRedirectTargets(message, "Record-Route", policy.blockPrivateRecordRoute,
                             policy.contactHostAllowlist, findings);
    }

    auditSdpBody(message, policy, findings);

    return findings;
}

SipAuditResult auditSip(std::string_view bytes, const SipPolicy& policy) {
    SipAuditResult result;
    Frame frame = frameSipMessage(bytes);
    result.message = std::move(frame.message);
    result.findings = auditSipMessage(result.message, policy);
    if (!frame.complete) {
        addFinding(result.findings, "SIP_MESSAGE_TRUNCATED",
                   "Buffer does not contain a complete SIP message (header block "
                   "or declared body is cut off)",
                   Severity::Error);
    }
    result.ok = !hasError(result.findings);
    return result;
}

std::vector<Finding> CSeqGuard::observe(const SipMessage& message) {
    std::vector<Finding> findings;
    const Header* cseq = findHeader(message, "CSeq");
    if (cseq == nullptr) {
        return findings;
    }
    long long number = 0;
    std::string method;
    if (!parseCSeqValue(cseq->value, number, method)) {
        return findings;
    }

    std::string callId;
    if (const Header* callIdHeader = findHeader(message, "Call-ID")) {
        callId = callIdHeader->value;
    }
    std::string fromTag;
    if (const Header* from = findHeader(message, "From")) {
        fromTag = extractParameter(from->value, "tag");
    }
    const std::string dialogKey = callId + "|" + fromTag;

    DialogState& state = dialogs_[dialogKey];
    if (state.seen && number < state.lastCSeq) {
        addFinding(findings, "SIP_CSEQ_ROLLBACK",
                   "CSeq sequence regressed from " +
                       std::to_string(state.lastCSeq) + " to " +
                       std::to_string(number) + " within dialog '" + dialogKey +
                       "' (rollback/replay attack)",
                   Severity::Error, "CSeq", cseq->offset);
    } else {
        state.lastCSeq = number;
        state.seen = true;
    }
    return findings;
}

void CSeqGuard::reset() {
    dialogs_.clear();
}

TcpStreamResult auditTcpStream(std::string_view stream, const SipPolicy& policy) {
    TcpStreamResult result;
    CSeqGuard guard(policy);

    std::size_t offset = 0;
    while (offset < stream.size()) {
        const std::string_view remaining = stream.substr(offset);
        Frame frame = frameSipMessage(remaining);

        if (!frame.complete) {
            addFinding(result.findings, "SIP_STREAM_TRUNCATED",
                       "Incomplete SIP frame at stream offset " +
                           std::to_string(offset),
                       Severity::Error, {}, offset);
            break;
        }

        SipMessage message = std::move(frame.message);
        std::vector<Finding> findings = auditSipMessage(message, policy);
        std::vector<Finding> rollback = guard.observe(message);
        for (Finding& finding : rollback) {
            findings.push_back(std::move(finding));
        }

        if (!message.startLineValid) {
            addFinding(findings, "SIP_STREAM_BOUNDARY_MISMATCH",
                       "Frame boundary does not align with a valid SIP start "
                       "line at stream offset " + std::to_string(offset) +
                           "; Content-Length/actual-boundary desynchronisation "
                           "or pipeline smuggling",
                       Severity::Error, {}, offset);
        }

        for (Finding& finding : findings) {
            result.findings.push_back(std::move(finding));
        }
        result.messages.push_back(std::move(message));
        ++result.framedCount;

        if (frame.consumed == 0) {
            addFinding(result.findings, "SIP_STREAM_BOUNDARY_MISMATCH",
                       "Framer made no progress at stream offset " +
                           std::to_string(offset),
                       Severity::Error, {}, offset);
            break;
        }
        offset += frame.consumed;
    }

    result.ok = !hasError(result.findings);
    return result;
}

} // namespace sbc

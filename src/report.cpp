#include "arinc653/report.hpp"

#include "arinc653/json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>

namespace arinc653 {

const char* toString(Severity severity) {
    switch (severity) {
    case Severity::Info: return "INFO";
    case Severity::Warning: return "WARNING";
    case Severity::Error: return "ERROR";
    }
    return "UNKNOWN";
}

Severity parseSeverity(const std::string& text, Severity fallback) {
    std::string lowered;
    lowered.reserve(text.size());
    for (char ch : text) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (lowered == "error" || lowered == "err" || lowered == "fatal") return Severity::Error;
    if (lowered == "warning" || lowered == "warn") return Severity::Warning;
    if (lowered == "info" || lowered == "note") return Severity::Info;
    return fallback;
}

void ValidationReport::add(Finding finding) {
    findings_.push_back(std::move(finding));
}

void ValidationReport::addError(std::string code, std::string message, std::string path,
                               std::vector<std::string> related) {
    Finding finding(Severity::Error, std::move(code), std::move(message), std::move(path));
    finding.related = std::move(related);
    findings_.push_back(std::move(finding));
}

void ValidationReport::addWarning(std::string code, std::string message, std::string path,
                                 std::vector<std::string> related) {
    Finding finding(Severity::Warning, std::move(code), std::move(message), std::move(path));
    finding.related = std::move(related);
    findings_.push_back(std::move(finding));
}

void ValidationReport::addInfo(std::string code, std::string message, std::string path,
                              std::vector<std::string> related) {
    Finding finding(Severity::Info, std::move(code), std::move(message), std::move(path));
    finding.related = std::move(related);
    findings_.push_back(std::move(finding));
}

std::size_t ValidationReport::count(Severity severity) const {
    return static_cast<std::size_t>(std::count_if(
        findings_.begin(), findings_.end(),
        [severity](const Finding& finding) { return finding.severity == severity; }));
}

std::vector<const Finding*> ValidationReport::byCode(const std::string& code) const {
    std::vector<const Finding*> matches;
    for (const Finding& finding : findings_) {
        if (finding.code == code) matches.push_back(&finding);
    }
    return matches;
}

bool ValidationReport::hasCode(const std::string& code) const {
    return std::any_of(findings_.begin(), findings_.end(),
                       [&code](const Finding& finding) { return finding.code == code; });
}

bool ValidationReport::hasErrors() const {
    return count(Severity::Error) > 0;
}

bool ValidationReport::hasWarnings() const {
    return count(Severity::Warning) > 0;
}

std::string ValidationReport::toText() const {
    std::ostringstream out;
    for (const Finding& finding : findings_) {
        out << '[' << toString(finding.severity) << "] " << finding.code << ": " << finding.message;
        if (!finding.path.empty()) out << "  (" << finding.path << ')';
        if (!finding.related.empty()) {
            out << "  entities: ";
            for (std::size_t i = 0; i < finding.related.size(); ++i) {
                if (i) out << ", ";
                out << finding.related[i];
            }
        }
        out << '\n';
    }

    const std::size_t errors = count(Severity::Error);
    const std::size_t warnings = count(Severity::Warning);
    const std::size_t infos = count(Severity::Info);
    out << "Summary: " << errors << " error(s), " << warnings << " warning(s), "
        << infos << " info finding(s); "
        << (errors == 0 ? "configuration accepted by verification gate."
                         : "deployment blocked by verification gate.")
        << '\n';
    return out.str();
}

std::string ValidationReport::toJson() const {
    json::Value root = json::Value::makeObject();
    root.set("ok", json::Value::makeBool(!hasErrors()));
    root.set("error_count", json::Value::makeNumber(static_cast<double>(count(Severity::Error))));
    root.set("warning_count", json::Value::makeNumber(static_cast<double>(count(Severity::Warning))));
    root.set("info_count", json::Value::makeNumber(static_cast<double>(count(Severity::Info))));

    json::Value items = json::Value::makeArray();
    for (const Finding& finding : findings_) {
        json::Value item = json::Value::makeObject();
        item.set("severity", json::Value::makeString(toString(finding.severity)));
        item.set("code", json::Value::makeString(finding.code));
        item.set("message", json::Value::makeString(finding.message));
        item.set("path", json::Value::makeString(finding.path));
        json::Value related = json::Value::makeArray();
        for (const std::string& entity : finding.related) {
            related.pushBack(json::Value::makeString(entity));
        }
        item.set("related", std::move(related));
        items.pushBack(std::move(item));
    }
    root.set("findings", std::move(items));
    return root.dump(2);
}

} // namespace arinc653

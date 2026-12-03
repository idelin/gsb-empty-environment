#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace arinc653 {

enum class Severity {
    Info,
    Warning,
    Error
};

const char* toString(Severity severity);

Severity parseSeverity(const std::string& text, Severity fallback = Severity::Info);

// A single verification finding. `code` is a stable machine-readable identifier
// (e.g. "MEMORY_OVERLAP"); `path` is an optional JSON-style configuration path;
// `related` lists the identifiers of the entities involved.
struct Finding {
    Severity severity = Severity::Error;
    std::string code;
    std::string message;
    std::string path;
    std::vector<std::string> related;

    Finding() = default;
    Finding(Severity severity_, std::string code_, std::string message_)
        : severity(severity_), code(std::move(code_)), message(std::move(message_)) {}
    Finding(Severity severity_, std::string code_, std::string message_, std::string path_)
        : severity(severity_),
          code(std::move(code_)),
          message(std::move(message_)),
          path(std::move(path_)) {}
};

// Accumulates findings produced by the verification engines and renders them
// as human-readable text or machine-readable JSON.
class ValidationReport {
public:
    void add(Finding finding);

    void addError(std::string code, std::string message, std::string path = {},
                  std::vector<std::string> related = {});
    void addWarning(std::string code, std::string message, std::string path = {},
                    std::vector<std::string> related = {});
    void addInfo(std::string code, std::string message, std::string path = {},
                 std::vector<std::string> related = {});

    const std::vector<Finding>& findings() const noexcept { return findings_; }

    std::size_t count(Severity severity) const;
    std::vector<const Finding*> byCode(const std::string& code) const;
    bool hasCode(const std::string& code) const;

    bool hasErrors() const;
    bool hasWarnings() const;

    // True when no Error finding was raised. Warnings do not reject a
    // deployment unless the caller opts into warnings-as-errors.
    bool ok() const { return !hasErrors(); }

    std::string toText() const;
    std::string toJson() const;

private:
    std::vector<Finding> findings_;
};

} // namespace arinc653

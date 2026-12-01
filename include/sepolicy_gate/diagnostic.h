#pragma once

#include <string>
#include <vector>

namespace sepgate {

// Severity of a gate diagnostic. Error findings make the gate fail.
enum class Severity { Info, Warning, Error };

const char* severityName(Severity severity);

// Source coordinate (1-based line/column) inside a parsed policy document.
struct SourceLocation {
    std::string file;
    int line = 0;
    int column = 0;
};

// A single audit result: a violated baseline, a risky path or a parse problem.
struct Finding {
    std::string code;                  // Stable machine-readable code, e.g. NEVERALLOW_VIOLATION.
    Severity severity = Severity::Error;
    std::string message;               // Human-readable explanation (Chinese/English mixed OK).
    SourceLocation location;           // Primary statement location.
    std::vector<SourceLocation> evidence; // Additional supporting locations.
    std::string detail;                // Expanded sets / permutations / path trace.
};

// Convenience constructors used across the library.
Finding makeFinding(std::string code, Severity severity, std::string message,
                    SourceLocation location = {});

} // namespace sepgate

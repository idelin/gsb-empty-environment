#pragma once

#include "arinc653/json.hpp"
#include "arinc653/report.hpp"
#include "arinc653/types.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace arinc653 {

// Result of converting a JSON document into a typed SystemConfig. Structural
// conversion problems are returned as findings so callers can merge them into
// a ValidationReport; syntax errors are reported via ConfigParseException.
struct ConfigLoadResult {
    SystemConfig config;
    std::vector<Finding> findings;
};

class ConfigParseException : public std::runtime_error {
public:
    ConfigParseException(std::string message, std::size_t offset, int line, int column);

    const char* what() const noexcept override;
    std::size_t offset() const noexcept { return offset_; }
    int line() const noexcept { return line_; }
    int column() const noexcept { return column_; }

private:
    std::string formatted_;
    std::size_t offset_;
    int line_;
    int column_;
};

// Parses JSON text and converts it to a SystemConfig. Throws
// ConfigParseException (or json::ParseError) on malformed JSON.
ConfigLoadResult loadConfigFromText(const std::string& text);

// Converts an already-parsed JSON value. Never throws for schema problems;
// they are collected in ConfigLoadResult::findings.
ConfigLoadResult loadConfigFromJson(const json::Value& root);

// Reads and loads a configuration file. Throws std::runtime_error for I/O
// failures and ConfigParseException for malformed JSON.
ConfigLoadResult loadConfigFromFile(const std::string& path);

// Parses an address/size literal: decimal integers, 0x-prefixed hexadecimal
// and optional trailing 'K'/'M'/'G' (binary) suffixes.
U64 parseSizeLiteral(const std::string& text);

} // namespace arinc653

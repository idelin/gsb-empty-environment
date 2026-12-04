#include "te_integrity/tsd.hpp"

#include "te_integrity/sha256.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace te_integrity {
namespace {

struct Token {
    std::string key;
    std::string value;
};

bool is_separator(char character) {
    return character == ' ' || character == '\t' || character == '|';
}

Status parse_quoted(const std::string& line, std::size_t& position, std::string& value) {
    ++position;
    value.clear();
    while (position < line.size()) {
        const char character = line[position];
        if (character == '"') {
            ++position;
            return Status::success();
        }
        if (character == '\\') {
            if (position + 1 >= line.size()) {
                return Status(ErrorCode::InvalidField,
                              "unterminated escape sequence in quoted field");
            }
            const char escaped = line[position + 1];
            if (escaped == '"' || escaped == '\\') {
                value.push_back(escaped);
                position += 2;
                continue;
            }
            value.push_back('\\');
            value.push_back(escaped);
            position += 2;
            continue;
        }
        value.push_back(character);
        ++position;
    }
    return Status(ErrorCode::InvalidField, "unterminated quoted field");
}

Status tokenize_record(const std::string& line, std::vector<Token>& tokens) {
    std::size_t position = 0;
    while (position < line.size()) {
        while (position < line.size() && is_separator(line[position])) {
            ++position;
        }
        if (position >= line.size()) {
            break;
        }

        Token token;
        if (line[position] == '"') {
            Status result = parse_quoted(line, position, token.value);
            if (!result.ok()) {
                return result;
            }
            if (position < line.size() && !is_separator(line[position])) {
                return Status(ErrorCode::InvalidField,
                              "quoted positional field must be followed by a separator");
            }
            tokens.push_back(std::move(token));
            continue;
        }

        const std::size_t token_start = position;
        while (position < line.size() &&
               !is_separator(line[position]) &&
               line[position] != '=') {
            ++position;
        }

        if (position < line.size() && line[position] == '=') {
            std::string key = line.substr(token_start, position - token_start);
            bool valid_key = !key.empty();
            for (const char character : key) {
                const unsigned char byte = static_cast<unsigned char>(character);
                if (!std::isalnum(byte) && character != '_' && character != '-') {
                    valid_key = false;
                    break;
                }
            }
            if (valid_key) {
                ++position;
                if (position < line.size() && line[position] == '"') {
                    Status result = parse_quoted(line, position, token.value);
                    if (!result.ok()) {
                        return result;
                    }
                    if (position < line.size() && !is_separator(line[position])) {
                        return Status(ErrorCode::InvalidField,
                                      "quoted field must be followed by a separator");
                    }
                } else {
                    const std::size_t value_start = position;
                    while (position < line.size() && !is_separator(line[position])) {
                        ++position;
                    }
                    token.value = line.substr(value_start, position - value_start);
                }
                token.key = std::move(key);
                tokens.push_back(std::move(token));
                continue;
            }
            position = token_start;
        }

        while (position < line.size() && !is_separator(line[position])) {
            ++position;
        }
        token.value = line.substr(token_start, position - token_start);
        tokens.push_back(std::move(token));
    }
    return Status::success();
}

Status canonical_field_name(const std::string& key, std::string& field) {
    std::string lowered;
    lowered.reserve(key.size());
    for (const char character : key) {
        lowered.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(character))));
    }

    if (lowered == "path") {
        field = "path";
    } else if (lowered == "owner" || lowered == "user" || lowered == "uid") {
        field = "owner";
    } else if (lowered == "group" || lowered == "gid") {
        field = "group";
    } else if (lowered == "mode" || lowered == "perm" || lowered == "permissions") {
        field = "mode";
    } else if (lowered == "suid" || lowered == "setuid") {
        field = "suid";
    } else if (lowered == "sgid" || lowered == "setgid") {
        field = "sgid";
    } else if (lowered == "size" || lowered == "filesize") {
        field = "size";
    } else if (lowered == "sha256" || lowered == "hash" || lowered == "digest") {
        field = "sha256";
    } else if (lowered == "signature" || lowered == "sig") {
        field = "signature";
    } else {
        return Status(ErrorCode::InvalidField, "unknown TSD field: " + key);
    }
    return Status::success();
}

Status parse_octal_mode(const std::string& value, std::uint16_t& mode) {
    std::string digits = value;
    if (digits.size() >= 2 && digits[0] == '0' &&
        (digits[1] == 'o' || digits[1] == 'O')) {
        digits = digits.substr(2);
    }
    if (digits.empty()) {
        return Status(ErrorCode::InvalidMode, "mode is empty");
    }

    std::uint32_t parsed = 0;
    for (const char character : digits) {
        if (character < '0' || character > '7') {
            return Status(ErrorCode::InvalidMode,
                          "mode must be an octal value with no more than 07777: " + value);
        }
        parsed = parsed * 8u + static_cast<std::uint32_t>(character - '0');
        if (parsed > 07777u) {
            return Status(ErrorCode::InvalidMode,
                          "mode exceeds 07777: " + value);
        }
    }
    mode = static_cast<std::uint16_t>(parsed);
    return Status::success();
}

Status parse_boolean(const std::string& value, bool& result) {
    std::string lowered;
    lowered.reserve(value.size());
    for (const char character : value) {
        lowered.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(character))));
    }
    if (lowered == "1" || lowered == "true" || lowered == "yes" || lowered == "on") {
        result = true;
        return Status::success();
    }
    if (lowered == "0" || lowered == "false" || lowered == "no" || lowered == "off") {
        result = false;
        return Status::success();
    }
    return Status(ErrorCode::InvalidField, "invalid boolean value: " + value);
}

Status parse_size(const std::string& value, std::uint64_t& size) {
    if (value.empty()) {
        return Status(ErrorCode::InvalidField, "size is empty");
    }
    std::uint64_t parsed = 0;
    for (const char character : value) {
        if (character < '0' || character > '9') {
            return Status(ErrorCode::InvalidField,
                          "size must be an unsigned decimal integer: " + value);
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(character - '0');
        if (parsed > (UINT64_MAX - digit) / 10u) {
            return Status(ErrorCode::InvalidField, "size overflows uint64: " + value);
        }
        parsed = parsed * 10u + digit;
    }
    size = parsed;
    return Status::success();
}

bool is_safe_opaque_token(const std::string& value) {
    if (value.empty()) {
        return false;
    }
    for (const unsigned char character : value) {
        if (character < 0x20u || character == 0x7fu || std::isspace(character) ||
            character == '|' || character == '=' || character == '"') {
            return false;
        }
    }
    return true;
}

bool is_safe_signature(const std::string& value) {
    if (value.empty()) {
        return false;
    }
    for (const unsigned char character : value) {
        if (character < 0x20u || character == 0x7fu || std::isspace(character)) {
            return false;
        }
    }
    return true;
}

Status require_field(const std::unordered_map<std::string, std::string>& fields,
                     const std::string& name,
                     std::size_t line) {
    if (fields.find(name) == fields.end()) {
        return Status(ErrorCode::InvalidField,
                      "missing required TSD field: " + name,
                      line);
    }
    return Status::success();
}

std::string format_octal_mode(std::uint16_t mode) {
    std::ostringstream output;
    output << '0' << std::oct << static_cast<unsigned int>(mode);
    return output.str();
}

}

std::string TsdEntry::signed_payload() const {
    std::ostringstream output;
    output << "te-tsd-record-v1\n";
    output << "path=" << path << '\n';
    output << "owner=" << owner << '\n';
    output << "group=" << group << '\n';
    output << "mode=" << format_octal_mode(mode) << '\n';
    output << "suid=" << (suid ? "1" : "0") << '\n';
    output << "sgid=" << (sgid ? "1" : "0") << '\n';
    output << "size=" << size << '\n';
    output << "sha256=" << sha256 << '\n';
    return output.str();
}

TsdParser::TsdParser(PathGuard path_guard)
    : path_guard_(std::move(path_guard)) {}

TsdLoadResult TsdParser::parse(std::string_view text,
                               const TsdLoadOptions& options) const {
    TsdLoadResult result;
    if (!path_guard_.status().ok()) {
        result.status = path_guard_.status();
        return result;
    }
    if (!options.verifier) {
        result.status = Status(ErrorCode::InvalidArgument,
                               "a signature verifier callback is required");
        return result;
    }

    std::unordered_set<std::string> seen_paths;
    std::size_t line_number = 0;
    std::size_t position = 0;
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xefu &&
        static_cast<unsigned char>(text[1]) == 0xbbu &&
        static_cast<unsigned char>(text[2]) == 0xbfu) {
        position = 3;
    }

    while (position <= text.size()) {
        std::size_t line_end = text.find('\n', position);
        if (line_end == std::string_view::npos) {
            line_end = text.size();
        }
        std::string line(text.substr(position, line_end - position));
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        ++line_number;
        position = line_end == text.size() ? text.size() + 1 : line_end + 1;

        std::size_t first = 0;
        while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) {
            ++first;
        }
        if (first == line.size() || line[first] == '#') {
            continue;
        }

        std::vector<Token> tokens;
        Status token_status = tokenize_record(line, tokens);
        if (!token_status.ok()) {
            token_status.line = line_number;
            result.status = token_status;
            return result;
        }

        std::unordered_map<std::string, std::string> fields;
        for (const Token& token : tokens) {
            std::string field;
            if (token.key.empty()) {
                field = "path";
            } else {
                Status field_status = canonical_field_name(token.key, field);
                if (!field_status.ok()) {
                    field_status.line = line_number;
                    result.status = field_status;
                    return result;
                }
            }
            if (fields.find(field) != fields.end()) {
                result.status = Status(ErrorCode::InvalidField,
                                       "duplicate TSD field: " + field,
                                       line_number);
                return result;
            }
            fields.emplace(field, token.value);
        }

        Status field_status = require_field(fields, "path", line_number);
        if (!field_status.ok()) {
            result.status = field_status;
            return result;
        }
        field_status = require_field(fields, "owner", line_number);
        if (!field_status.ok()) {
            result.status = field_status;
            return result;
        }
        field_status = require_field(fields, "group", line_number);
        if (!field_status.ok()) {
            result.status = field_status;
            return result;
        }
        field_status = require_field(fields, "mode", line_number);
        if (!field_status.ok()) {
            result.status = field_status;
            return result;
        }
        field_status = require_field(fields, "size", line_number);
        if (!field_status.ok()) {
            result.status = field_status;
            return result;
        }
        field_status = require_field(fields, "sha256", line_number);
        if (!field_status.ok()) {
            result.status = field_status;
            return result;
        }
        field_status = require_field(fields, "signature", line_number);
        if (!field_status.ok()) {
            result.status = field_status;
            return result;
        }

        TsdEntry entry;
        if (!is_safe_opaque_token(fields["owner"])) {
            result.status = Status(ErrorCode::InvalidField,
                                   "invalid owner field",
                                   line_number);
            return result;
        }
        entry.owner = fields["owner"];

        if (!is_safe_opaque_token(fields["group"])) {
            result.status = Status(ErrorCode::InvalidField,
                                   "invalid group field",
                                   line_number);
            return result;
        }
        entry.group = fields["group"];

        if (!is_safe_signature(fields["signature"])) {
            result.status = Status(ErrorCode::SignatureMissing,
                                   "signature is empty or contains invalid characters",
                                   line_number);
            return result;
        }
        entry.signature = fields["signature"];

        field_status = parse_octal_mode(fields["mode"], entry.mode);
        if (!field_status.ok()) {
            field_status.line = line_number;
            result.status = field_status;
            return result;
        }

        const bool mode_suid = (entry.mode & 04000u) != 0;
        const bool mode_sgid = (entry.mode & 02000u) != 0;
        if (fields.find("suid") != fields.end()) {
            field_status = parse_boolean(fields["suid"], entry.suid);
            if (!field_status.ok()) {
                field_status.line = line_number;
                result.status = field_status;
                return result;
            }
            if (entry.suid != mode_suid) {
                result.status = Status(ErrorCode::InvalidField,
                                       "suid flag disagrees with mode bits",
                                       line_number);
                return result;
            }
        } else {
            entry.suid = mode_suid;
        }
        if (fields.find("sgid") != fields.end()) {
            field_status = parse_boolean(fields["sgid"], entry.sgid);
            if (!field_status.ok()) {
                field_status.line = line_number;
                result.status = field_status;
                return result;
            }
            if (entry.sgid != mode_sgid) {
                result.status = Status(ErrorCode::InvalidField,
                                       "sgid flag disagrees with mode bits",
                                       line_number);
                return result;
            }
        } else {
            entry.sgid = mode_sgid;
        }

        field_status = parse_size(fields["size"], entry.size);
        if (!field_status.ok()) {
            field_status.line = line_number;
            result.status = field_status;
            return result;
        }

        std::string digest;
        if (!normalize_sha256_hex(fields["sha256"], digest)) {
            result.status = Status(ErrorCode::InvalidDigest,
                                   "sha256 must be exactly 64 hexadecimal characters",
                                   line_number);
            return result;
        }
        entry.sha256 = std::move(digest);

        std::string canonical_path;
        field_status = path_guard_.resolve(fields["path"], false, canonical_path);
        if (!field_status.ok()) {
            field_status.line = line_number;
            result.status = field_status;
            return result;
        }
        entry.path = canonical_path;

        if (!seen_paths.insert(entry.path).second) {
            result.status = Status(ErrorCode::DuplicatePath,
                                   "duplicate canonical TSD path: " + entry.path,
                                   line_number);
            return result;
        }

        const std::string payload = entry.signed_payload();
        bool trusted = false;
        try {
            trusted = options.verifier(payload, entry.signature);
        } catch (...) {
            result.status = Status(ErrorCode::SignatureRejected,
                                   "signature verifier threw an exception",
                                   line_number);
            return result;
        }
        if (!trusted && !options.allow_untrusted) {
            result.status = Status(ErrorCode::SignatureRejected,
                                   "signature rejected for canonical path: " + entry.path,
                                   line_number);
            return result;
        }
        entry.signature_trusted = trusted;

        result.entries.push_back(std::move(entry));
    }

    result.status = Status::success();
    return result;
}

TsdLoadResult TsdParser::parse_file(const std::string& file_path,
                                    const TsdLoadOptions& options) const {
    std::ifstream input(file_path, std::ios::binary);
    if (!input) {
        return TsdLoadResult{
            Status(ErrorCode::IoError, "unable to open TSD file: " + file_path),
            {}};
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    if (input.bad()) {
        return TsdLoadResult{
            Status(ErrorCode::IoError, "unable to read TSD file: " + file_path),
            {}};
    }
    return parse(buffer.str(), options);
}

TsdDatabase::TsdDatabase(const PolicyState& policy, std::string trusted_root)
    : policy_(policy), path_guard_(std::move(trusted_root)) {}

TsdLoadResult TsdDatabase::load_text(std::string_view text,
                                     const TsdLoadOptions& options) {
    if (policy_.is_locked()) {
        return TsdLoadResult{
            Status(ErrorCode::PolicyLocked,
                   "LOCK_KERN_POLICIES is set; TSD modification is rejected"),
            {}};
    }

    TsdLoadResult parsed = TsdParser(path_guard_).parse(text, options);
    if (!parsed.status.ok()) {
        parsed.entries.clear();
        return parsed;
    }

    std::unique_lock<std::mutex> database_lock(mutex_);
    PolicyState::MutationLease lease;
    if (!policy_.try_acquire_mutation(lease)) {
        parsed.entries.clear();
        parsed.status = Status(ErrorCode::PolicyLocked,
                               "LOCK_KERN_POLICIES is set; TSD modification is rejected");
        return parsed;
    }

    std::unordered_map<std::string, TsdEntry> replacement;
    replacement.reserve(parsed.entries.size());
    for (const TsdEntry& entry : parsed.entries) {
        replacement.emplace(entry.path, entry);
    }
    entries_.swap(replacement);
    return parsed;
}

TsdLoadResult TsdDatabase::load_file(const std::string& file_path,
                                     const TsdLoadOptions& options) {
    if (policy_.is_locked()) {
        return TsdLoadResult{
            Status(ErrorCode::PolicyLocked,
                   "LOCK_KERN_POLICIES is set; TSD modification is rejected"),
            {}};
    }
    std::ifstream input(file_path, std::ios::binary);
    if (!input) {
        return TsdLoadResult{
            Status(ErrorCode::IoError, "unable to open TSD file: " + file_path),
            {}};
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    if (input.bad()) {
        return TsdLoadResult{
            Status(ErrorCode::IoError, "unable to read TSD file: " + file_path),
            {}};
    }
    return load_text(buffer.str(), options);
}

Status TsdDatabase::clear() {
    if (policy_.is_locked()) {
        return Status(ErrorCode::PolicyLocked,
                      "LOCK_KERN_POLICIES is set; TSD modification is rejected");
    }
    std::unique_lock<std::mutex> database_lock(mutex_);
    PolicyState::MutationLease lease;
    if (!policy_.try_acquire_mutation(lease)) {
        return Status(ErrorCode::PolicyLocked,
                      "LOCK_KERN_POLICIES is set; TSD modification is rejected");
    }
    entries_.clear();
    return Status::success();
}

Status TsdDatabase::erase(std::string_view canonical_path) {
    if (policy_.is_locked()) {
        return Status(ErrorCode::PolicyLocked,
                      "LOCK_KERN_POLICIES is set; TSD modification is rejected");
    }
    std::unique_lock<std::mutex> database_lock(mutex_);
    PolicyState::MutationLease lease;
    if (!policy_.try_acquire_mutation(lease)) {
        return Status(ErrorCode::PolicyLocked,
                      "LOCK_KERN_POLICIES is set; TSD modification is rejected");
    }
    const auto iterator = entries_.find(std::string(canonical_path));
    if (iterator == entries_.end()) {
        return Status(ErrorCode::NotInTsd,
                      "canonical path is not present in TSD");
    }
    entries_.erase(iterator);
    return Status::success();
}

bool TsdDatabase::lookup(const std::string& canonical_path, TsdEntry& entry) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto iterator = entries_.find(canonical_path);
    if (iterator == entries_.end()) {
        return false;
    }
    entry = iterator->second;
    return true;
}

std::size_t TsdDatabase::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::vector<std::string> TsdDatabase::paths() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> output;
    output.reserve(entries_.size());
    for (const auto& item : entries_) {
        output.push_back(item.first);
    }
    std::sort(output.begin(), output.end());
    return output;
}

}

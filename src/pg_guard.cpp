#include "pg_guard/pg_guard.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <utility>

namespace pg_guard {

namespace {

bool is_ascii_digit(char value) noexcept {
  return value >= '0' && value <= '9';
}

bool is_ascii_letter(char value) noexcept {
  return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z');
}

bool is_identifier_start(char value) noexcept {
  return value == '_' || is_ascii_letter(value);
}

bool is_identifier_part(char value) noexcept {
  return is_identifier_start(value) || is_ascii_digit(value);
}

bool is_sql_space(char value) noexcept {
  return value == ' ' || value == '\t' || value == '\n' || value == '\r' ||
         value == '\v' || value == '\f';
}

std::string to_upper_ascii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](char ch) { return static_cast<char>(std::toupper(static_cast<unsigned char>(ch))); });
  return value;
}

Issue make_issue(IssueCode code, std::string message, size_t offset = 0) {
  return Issue{code, std::move(message), std::string{}, offset};
}

uint16_t read_be16(const uint8_t* data) noexcept {
  return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) |
                              static_cast<uint16_t>(data[1]));
}

uint32_t read_be32(const uint8_t* data) noexcept {
  return (static_cast<uint32_t>(data[0]) << 24) |
         (static_cast<uint32_t>(data[1]) << 16) |
         (static_cast<uint32_t>(data[2]) << 8) |
         static_cast<uint32_t>(data[3]);
}

void append_be32(std::vector<uint8_t>& out, uint32_t value) {
  out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
  out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
  out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
  out.push_back(static_cast<uint8_t>(value & 0xFFU));
}

bool read_c_string(const std::vector<uint8_t>& payload, size_t& offset,
                  std::string& result) {
  if (offset > payload.size()) {
    return false;
  }
  const size_t start = offset;
  while (offset < payload.size() && payload[offset] != 0U) {
    ++offset;
  }
  if (offset == payload.size()) {
    return false;
  }
  result.assign(reinterpret_cast<const char*>(payload.data() + start),
                offset - start);
  ++offset;
  return true;
}

std::vector<uint8_t> base64_decode(const std::string& input, bool& valid) {
  static const std::array<int, 256> table = [] {
    std::array<int, 256> values{};
    values.fill(-1);
    for (int i = 0; i < 26; ++i) {
      values[static_cast<unsigned char>('A' + i)] = i;
      values[static_cast<unsigned char>('a' + i)] = i + 26;
    }
    for (int i = 0; i < 10; ++i) {
      values[static_cast<unsigned char>('0' + i)] = i + 52;
    }
    values[static_cast<unsigned char>('+')] = 62;
    values[static_cast<unsigned char>('/')] = 63;
    return values;
  }();

  std::vector<uint8_t> output;
  uint32_t accumulator = 0;
  int bits = 0;
  bool padding_seen = false;

  for (char raw_ch : input) {
    const unsigned char ch = static_cast<unsigned char>(raw_ch);
    if (ch == '=') {
      padding_seen = true;
      continue;
    }
    if (padding_seen || std::isspace(static_cast<int>(ch)) != 0) {
      continue;
    }
    const int value = table[ch];
    if (value < 0) {
      valid = false;
      return {};
    }
    accumulator = (accumulator << 6) | static_cast<uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      output.push_back(static_cast<uint8_t>((accumulator >> bits) & 0xFFU));
      accumulator &= (bits == 0) ? 0U : ((1U << bits) - 1U);
    }
  }

  valid = true;
  return output;
}

size_t skip_line_comment(const std::string& sql, size_t index) noexcept {
  while (index < sql.size() && sql[index] != '\n') {
    ++index;
  }
  if (index < sql.size() && sql[index] == '\n') {
    ++index;
  }
  return index;
}

size_t skip_block_comment(const std::string& sql, size_t index, bool& terminated) {
  size_t depth = 0;
  while (index < sql.size()) {
    if (index + 1 < sql.size() && sql[index] == '/' && sql[index + 1] == '*') {
      ++depth;
      index += 2;
    } else if (index + 1 < sql.size() && sql[index] == '*' &&
               sql[index + 1] == '/') {
      --depth;
      index += 2;
      if (depth == 0) {
        terminated = true;
        return index;
      }
    } else {
      ++index;
    }
  }
  terminated = false;
  return index;
}

size_t skip_single_quoted_string(const std::string& sql, size_t index,
                                bool& terminated, bool escape_string) {
  ++index;  // Opening quote.
  while (index < sql.size()) {
    const char ch = sql[index];
    if (ch == '\'') {
      if (index + 1 < sql.size() && sql[index + 1] == '\'') {
        index += 2;
        continue;
      }
      ++index;
      terminated = true;
      return index;
    }
    if (escape_string && ch == '\\' && index + 1 < sql.size()) {
      index += 2;
      continue;
    }
    ++index;
  }
  terminated = false;
  return index;
}

size_t skip_double_quoted_identifier(const std::string& sql, size_t index,
                                     bool& terminated) {
  ++index;  // Opening quote.
  while (index < sql.size()) {
    if (sql[index] == '"') {
      if (index + 1 < sql.size() && sql[index + 1] == '"') {
        index += 2;
        continue;
      }
      ++index;
      terminated = true;
      return index;
    }
    ++index;
  }
  terminated = false;
  return index;
}

enum class DollarQuoteStatus : uint8_t {
  NotDollarQuote,
  Closed,
  Unterminated,
};

DollarQuoteStatus try_skip_dollar_quote(const std::string& sql, size_t index,
                                       size_t& next_index) {
  size_t tag_end = index + 1;
  std::string tag;

  if (tag_end < sql.size() && sql[tag_end] == '$') {
    tag_end += 1;  // The second '$' of "$$".
  } else {
    const size_t tag_start = index + 1;
    if (tag_start >= sql.size() || !is_identifier_start(sql[tag_start])) {
      return DollarQuoteStatus::NotDollarQuote;
    }
    tag_end = tag_start;
    while (tag_end < sql.size() && is_identifier_part(sql[tag_end])) {
      ++tag_end;
    }
    if (tag_end >= sql.size() || sql[tag_end] != '$') {
      return DollarQuoteStatus::NotDollarQuote;
    }
    tag.assign(sql, tag_start, tag_end - tag_start);
    tag_end += 1;  // Closing '$' of the opening tag.
  }

  const std::string closing = "$" + tag + "$";
  const size_t closing_start = sql.find(closing, tag_end);
  if (closing_start == std::string::npos) {
    next_index = sql.size();
    return DollarQuoteStatus::Unterminated;
  }
  next_index = closing_start + closing.size();
  return DollarQuoteStatus::Closed;
}

bool is_known_frontend_frame_type(char type) noexcept {
  switch (type) {
    case 'B':
    case 'C':
    case 'D':
    case 'E':
    case 'F':
    case 'H':
    case 'P':
    case 'Q':
    case 'S':
    case 'X':
    case 'c':
    case 'd':
    case 'f':
    case 'p':
      return true;
    default:
      return false;
  }
}

struct CodeToken {
  std::string text;
  size_t offset = 0;
};

std::vector<CodeToken> extract_code_tokens(const std::string& sql) {
  std::vector<CodeToken> tokens;
  size_t index = 0;

  while (index < sql.size()) {
    const char ch = sql[index];
    if (is_sql_space(ch)) {
      ++index;
      continue;
    }
    if (ch == '-' && index + 1 < sql.size() && sql[index + 1] == '-') {
      index = skip_line_comment(sql, index);
      continue;
    }
    if (ch == '/' && index + 1 < sql.size() && sql[index + 1] == '*') {
      bool terminated = false;
      index = skip_block_comment(sql, index, terminated);
      continue;
    }
    if (ch == '\'') {
      const bool escape_string =
          index > 0 && (sql[index - 1] == 'E' || sql[index - 1] == 'e') &&
          (index < 2 || !is_identifier_part(sql[index - 2]));
      bool terminated = false;
      index = skip_single_quoted_string(sql, index, terminated, escape_string);
      continue;
    }
    if (ch == '"') {
      bool terminated = false;
      index = skip_double_quoted_identifier(sql, index, terminated);
      continue;
    }
    if (ch == '$') {
      size_t next_index = index;
      const DollarQuoteStatus status = try_skip_dollar_quote(sql, index, next_index);
      if (status == DollarQuoteStatus::Closed ||
          status == DollarQuoteStatus::Unterminated) {
        index = next_index;
        continue;
      }
    }
    if (is_identifier_part(ch)) {
      const size_t start = index;
      std::string word;
      while (index < sql.size() && is_identifier_part(sql[index])) {
        word.push_back(sql[index]);
        ++index;
      }
      tokens.push_back(CodeToken{std::move(word), start});
      continue;
    }
    ++index;
  }

  return tokens;
}

void classify_statement(SqlStatement& statement, const SqlPolicy& policy) {
  const std::vector<CodeToken> tokens = extract_code_tokens(statement.text);
  if (tokens.empty()) {
    return;
  }

  std::vector<std::string> words;
  words.reserve(tokens.size());
  for (const CodeToken& token : tokens) {
    words.push_back(to_upper_ascii(token.text));
  }

  statement.command = words.front();

  if (words.front() == "COPY") {
    for (size_t i = 1; i + 1 < words.size(); ++i) {
      if (words[i] == "FROM" && words[i + 1] == "PROGRAM") {
        statement.command = "COPY ... FROM PROGRAM";
        if (policy.block_copy_from_program) {
          statement.forbidden = true;
          statement.forbidden_code = IssueCode::ForbiddenSqlCommand;
          statement.forbidden_reason = "COPY ... FROM PROGRAM can execute an operating-system command";
        }
        break;
      }
    }
    return;
  }

  if (words.front() == "ALTER" && words.size() > 1 &&
      (words[1] == "ROLE" || words[1] == "USER")) {
    statement.command = "ALTER " + words[1];
    if (policy.block_alter_role) {
      statement.forbidden = true;
      statement.forbidden_code = IssueCode::ForbiddenSqlCommand;
      statement.forbidden_reason = "role/account management command is disabled by policy";
    }
    return;
  }

  if (words.front() == "SET") {
    if (words.size() > 1 && words[1] == "ROLE") {
      statement.command = "SET ROLE";
      if (policy.block_set_role) {
        statement.forbidden = true;
        statement.forbidden_code = IssueCode::ForbiddenSqlCommand;
        statement.forbidden_reason = "SET ROLE changes execution privilege context";
      }
      return;
    }
    if (words.size() > 2 && (words[1] == "LOCAL" || words[1] == "SESSION") &&
        words[2] == "ROLE") {
      statement.command = "SET " + words[1] + " ROLE";
      if (policy.block_set_role) {
        statement.forbidden = true;
        statement.forbidden_code = IssueCode::ForbiddenSqlCommand;
        statement.forbidden_reason = "SET ROLE changes execution privilege context";
      }
      return;
    }
    if (words.size() > 2 && words[1] == "SESSION" &&
        words[2] == "AUTHORIZATION") {
      statement.command = "SET SESSION AUTHORIZATION";
      if (policy.block_set_role) {
        statement.forbidden = true;
        statement.forbidden_code = IssueCode::ForbiddenSqlCommand;
        statement.forbidden_reason = "session authorization changes execution privilege context";
      }
    }
    return;
  }

  if (policy.block_other_role_management && words.size() > 1 &&
      (words.front() == "CREATE" || words.front() == "DROP") &&
      words[1] == "ROLE") {
    statement.command = words.front() + " ROLE";
    statement.forbidden = true;
    statement.forbidden_code = IssueCode::ForbiddenSqlCommand;
    statement.forbidden_reason = "role management command is disabled by policy";
  }
}

}  // namespace

uint32_t read_big_endian_u32(const uint8_t* data) {
  return read_be32(data);
}

void write_big_endian_u32(std::vector<uint8_t>& out, uint32_t value) {
  append_be32(out, value);
}

const char* issue_code_name(IssueCode code) noexcept {
  switch (code) {
    case IssueCode::None: return "None";
    case IssueCode::InvalidFrameLength: return "InvalidFrameLength";
    case IssueCode::InvalidStartupCode: return "InvalidStartupCode";
    case IssueCode::MalformedStartupMessage: return "MalformedStartupMessage";
    case IssueCode::UnexpectedClientBytesBeforeSecurityResponse:
      return "UnexpectedClientBytesBeforeSecurityResponse";
    case IssueCode::InvalidSecurityResponseByte: return "InvalidSecurityResponseByte";
    case IssueCode::TlsRequiredButNotNegotiated: return "TlsRequiredButNotNegotiated";
    case IssueCode::WeakAuthenticationCleartext: return "WeakAuthenticationCleartext";
    case IssueCode::WeakAuthenticationMd5: return "WeakAuthenticationMd5";
    case IssueCode::UnsupportedAuthenticationMethod: return "UnsupportedAuthenticationMethod";
    case IssueCode::UnsupportedSaslMechanism: return "UnsupportedSaslMechanism";
    case IssueCode::SaslMechanismSelectionMismatch: return "SaslMechanismSelectionMismatch";
    case IssueCode::SaslChannelBindingMissing: return "SaslChannelBindingMissing";
    case IssueCode::SaslChannelBindingMismatch: return "SaslChannelBindingMismatch";
    case IssueCode::UnauthenticatedClientMessage: return "UnauthenticatedClientMessage";
    case IssueCode::DuplicateStartupMessage: return "DuplicateStartupMessage";
    case IssueCode::MultipleSqlStatements: return "MultipleSqlStatements";
    case IssueCode::SqlLexicalError: return "SqlLexicalError";
    case IssueCode::ForbiddenSqlCommand: return "ForbiddenSqlCommand";
    case IssueCode::InvalidParseMessage: return "InvalidParseMessage";
    case IssueCode::UnknownPreparedStatement: return "UnknownPreparedStatement";
    case IssueCode::PreparedStatementTenantMismatch: return "PreparedStatementTenantMismatch";
    case IssueCode::InvalidBindMessage: return "InvalidBindMessage";
    case IssueCode::ParameterCountMismatch: return "ParameterCountMismatch";
    case IssueCode::FormatCodeMismatch: return "FormatCodeMismatch";
    case IssueCode::UnknownPortal: return "UnknownPortal";
    case IssueCode::PortalTenantMismatch: return "PortalTenantMismatch";
    case IssueCode::InvalidExecuteMessage: return "InvalidExecuteMessage";
    case IssueCode::InvalidCloseMessage: return "InvalidCloseMessage";
    case IssueCode::UnexpectedCopyData: return "UnexpectedCopyData";
    case IssueCode::ProtocolStateViolation: return "ProtocolStateViolation";
    case IssueCode::InvalidClientFrame: return "InvalidClientFrame";
    case IssueCode::SessionBlocked: return "SessionBlocked";
  }
  return "UnknownIssueCode";
}

const char* phase_name(Phase phase) noexcept {
  switch (phase) {
    case Phase::Initial: return "Initial";
    case Phase::AwaitingSslResponse: return "AwaitingSslResponse";
    case Phase::AwaitingGssResponse: return "AwaitingGssResponse";
    case Phase::AwaitingStartup: return "AwaitingStartup";
    case Phase::Authenticating: return "Authenticating";
    case Phase::AwaitingReadyForQuery: return "AwaitingReadyForQuery";
    case Phase::Ready: return "Ready";
    case Phase::Cancelled: return "Cancelled";
    case Phase::Failed: return "Failed";
  }
  return "UnknownPhase";
}

std::string frame_type_name(char type) noexcept {
  if (type == '\0') {
    return "<startup>";
  }
  return std::string(1, type);
}

WireReader::WireReader(WireMode mode) : mode_(mode) {}

void WireReader::set_mode(WireMode mode) noexcept { mode_ = mode; }

WireMode WireReader::mode() const noexcept { return mode_; }

void WireReader::append(const uint8_t* data, size_t size) {
  if (data == nullptr || size == 0) {
    return;
  }
  buffer_.insert(buffer_.end(), data, data + size);
}

void WireReader::append(const std::vector<uint8_t>& data) {
  append(data.data(), data.size());
}

size_t WireReader::buffered_bytes() const noexcept {
  return buffer_.size() - position_;
}

void WireReader::clear() noexcept {
  buffer_.clear();
  position_ = 0;
}

void WireReader::compact() {
  if (position_ == 0) {
    return;
  }
  if (position_ == buffer_.size()) {
    buffer_.clear();
    position_ = 0;
    return;
  }
  if (position_ >= buffer_.size() / 2U) {
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(position_));
    position_ = 0;
  }
}

ReadStatus WireReader::next_frame(Frame& frame, Issue& issue) {
  compact();
  const size_t available = buffer_.size() - position_;

  if (mode_ == WireMode::Startup) {
    if (available < 4U) {
      return ReadStatus::NeedMore;
    }
    const uint32_t declared_length = read_be32(buffer_.data() + position_);
    if (declared_length < 8U) {
      issue = make_issue(IssueCode::InvalidFrameLength,
                         "startup frame length must include the 4-byte length field and request code",
                         position_);
      return ReadStatus::Malformed;
    }
    const size_t wire_size = static_cast<size_t>(declared_length);
    if (available < wire_size) {
      return ReadStatus::NeedMore;
    }

    frame = Frame{};
    frame.mode = WireMode::Startup;
    frame.declared_length = declared_length;
    frame.wire_size = wire_size;
    frame.payload.assign(buffer_.begin() + static_cast<std::ptrdiff_t>(position_ + 4U),
                          buffer_.begin() + static_cast<std::ptrdiff_t>(position_ + wire_size));
    if (!frame.payload.empty()) {
      frame.startup_code = read_be32(frame.payload.data());
    }
    position_ += wire_size;
    compact();
    return ReadStatus::Ready;
  }

  if (available < 5U) {
    return ReadStatus::NeedMore;
  }
  const uint8_t type_byte = buffer_[position_];
  const uint32_t declared_length = read_be32(buffer_.data() + position_ + 1U);
  if (declared_length < 4U) {
    issue = make_issue(IssueCode::InvalidFrameLength,
                       "regular frame length must include its 4-byte length field",
                       position_);
    return ReadStatus::Malformed;
  }
  const size_t wire_size = 1U + static_cast<size_t>(declared_length);
  if (available < wire_size) {
    return ReadStatus::NeedMore;
  }

  frame = Frame{};
  frame.mode = WireMode::Regular;
  frame.type = static_cast<char>(type_byte);
  frame.declared_length = declared_length;
  frame.wire_size = wire_size;
  frame.payload.assign(buffer_.begin() + static_cast<std::ptrdiff_t>(position_ + 5U),
                        buffer_.begin() + static_cast<std::ptrdiff_t>(position_ + wire_size));
  position_ += wire_size;
  compact();
  return ReadStatus::Ready;
}

bool parse_startup_request(const Frame& frame, StartupRequest& request, Issue& issue) {
  request = StartupRequest{};
  if (frame.mode != WireMode::Startup || frame.payload.size() < 4U) {
    issue = make_issue(IssueCode::MalformedStartupMessage, "startup frame is missing its request code");
    return false;
  }

  request.code = read_be32(frame.payload.data());
  switch (request.code) {
    case kSslRequestCode:
      request.kind = StartupRequest::Kind::SslRequest;
      if (frame.declared_length != 8U || frame.payload.size() != 4U) {
        issue = make_issue(IssueCode::MalformedStartupMessage,
                           "SSLRequest must be exactly length 8 with one request code");
        return false;
      }
      return true;

    case kGssEncRequestCode:
      request.kind = StartupRequest::Kind::GssEncRequest;
      if (frame.declared_length != 8U || frame.payload.size() != 4U) {
        issue = make_issue(IssueCode::MalformedStartupMessage,
                           "GSSENCRequest must be exactly length 8 with one request code");
        return false;
      }
      return true;

    case kCancelRequestCode:
      request.kind = StartupRequest::Kind::CancelRequest;
      if (frame.declared_length != 16U || frame.payload.size() != 12U ||
          frame.payload.size() < 12U) {
        issue = make_issue(IssueCode::MalformedStartupMessage,
                           "CancelRequest must contain request code, process ID and secret key");
        return false;
      }
      request.cancel_pid = read_be32(frame.payload.data() + 4U);
      request.cancel_secret = read_be32(frame.payload.data() + 8U);
      return true;

    case kStartupProtocolVersion: {
      request.kind = StartupRequest::Kind::StartupMessage;
      request.protocol_version = request.code;
      size_t offset = 4;
      bool terminated = false;
      while (offset < frame.payload.size()) {
        std::string key;
        if (!read_c_string(frame.payload, offset, key)) {
          issue = make_issue(IssueCode::MalformedStartupMessage,
                             "startup parameter key/value pair is not NUL-terminated");
          return false;
        }
        if (key.empty()) {
          if (offset != frame.payload.size()) {
            issue = make_issue(IssueCode::MalformedStartupMessage,
                               "trailing bytes after startup parameter terminator");
            return false;
          }
          terminated = true;
          break;
        }
        std::string value;
        if (!read_c_string(frame.payload, offset, value)) {
          issue = make_issue(IssueCode::MalformedStartupMessage,
                             "startup parameter value is not NUL-terminated");
          return false;
        }
        request.parameters.emplace(std::move(key), std::move(value));
      }
      if (!terminated) {
        issue = make_issue(IssueCode::MalformedStartupMessage,
                           "startup message is missing the final empty parameter key");
        return false;
      }
      const auto user = request.parameters.find("user");
      if (user == request.parameters.end() || user->second.empty()) {
        issue = make_issue(IssueCode::MalformedStartupMessage,
                           "startup message must contain a non-empty user parameter");
        return false;
      }
      return true;
    }

    default:
      request.kind = StartupRequest::Kind::Unknown;
      issue = make_issue(IssueCode::InvalidStartupCode,
                         "unknown untyped startup/request code",
                         0);
      return false;
  }
}

SqlReport inspect_sql(const std::string& sql, const Policy& policy) {
  SqlReport report;
  size_t statement_start = 0;
  size_t current_max_parameter = 0;
  std::vector<size_t> current_parameters;
  bool current_has_code = false;

  auto add_statement = [&](size_t content_end) {
    if (!current_has_code) {
      return;
    }
    SqlStatement statement;
    statement.text = sql.substr(statement_start, content_end - statement_start);
    statement.start_offset = statement_start;
    statement.end_offset = content_end;
    statement.parameter_indices = current_parameters;
    statement.max_parameter_index = current_max_parameter;
    classify_statement(statement, policy.sql);
    report.statements.push_back(std::move(statement));
  };

  size_t index = 0;
  while (index < sql.size()) {
    const char ch = sql[index];

    if (is_sql_space(ch)) {
      ++index;
      continue;
    }
    if (ch == '-' && index + 1 < sql.size() && sql[index + 1] == '-') {
      index = skip_line_comment(sql, index);
      continue;
    }
    if (ch == '/' && index + 1 < sql.size() && sql[index + 1] == '*') {
      bool terminated = false;
      index = skip_block_comment(sql, index, terminated);
      if (!terminated) {
        report.accepted = false;
        report.issue = make_issue(IssueCode::SqlLexicalError, "unterminated nested block comment");
        return report;
      }
      continue;
    }
    if (ch == '\'') {
      const bool escape_string =
          index > 0 && (sql[index - 1] == 'E' || sql[index - 1] == 'e') &&
          (index < 2 || !is_identifier_part(sql[index - 2]));
      bool terminated = false;
      index = skip_single_quoted_string(sql, index, terminated, escape_string);
      if (!terminated) {
        report.accepted = false;
        report.issue = make_issue(IssueCode::SqlLexicalError, "unterminated single-quoted string");
        return report;
      }
      current_has_code = true;
      continue;
    }
    if (ch == '"') {
      bool terminated = false;
      index = skip_double_quoted_identifier(sql, index, terminated);
      if (!terminated) {
        report.accepted = false;
        report.issue = make_issue(IssueCode::SqlLexicalError, "unterminated double-quoted identifier");
        return report;
      }
      current_has_code = true;
      continue;
    }
    if (ch == '$') {
      size_t next_index = index;
      const DollarQuoteStatus dollar_status = try_skip_dollar_quote(sql, index, next_index);
      if (dollar_status == DollarQuoteStatus::Closed) {
        index = next_index;
        current_has_code = true;
        continue;
      }
      if (dollar_status == DollarQuoteStatus::Unterminated) {
        report.accepted = false;
        report.issue = make_issue(IssueCode::SqlLexicalError, "unterminated dollar-quoted string");
        return report;
      }
    }
    if (ch == '$' && index + 1 < sql.size() && is_ascii_digit(sql[index + 1])) {
      size_t parameter_index = 0;
      size_t digit_index = index + 1;
      while (digit_index < sql.size() && is_ascii_digit(sql[digit_index])) {
        parameter_index = parameter_index * 10U +
                          static_cast<size_t>(sql[digit_index] - '0');
        ++digit_index;
      }
      current_parameters.push_back(parameter_index);
      current_max_parameter = std::max(current_max_parameter, parameter_index);
      report.parameter_count = std::max(report.parameter_count, parameter_index);
      current_has_code = true;
      index = digit_index;
      continue;
    }
    if (ch == ';') {
      add_statement(index);
      ++index;
      statement_start = index;
      current_has_code = false;
      current_max_parameter = 0;
      current_parameters.clear();
      continue;
    }

    current_has_code = true;
    ++index;
  }

  add_statement(sql.size());

  if (policy.sql.reject_multiple_statements && report.statements.size() > 1U) {
    report.accepted = false;
    report.issue = make_issue(
        IssueCode::MultipleSqlStatements,
        "Simple Query contains more than one executable SQL statement",
        report.statements[1].start_offset);
    return report;
  }

  for (const SqlStatement& statement : report.statements) {
    if (statement.forbidden) {
      report.accepted = false;
      report.issue = make_issue(statement.forbidden_code, statement.forbidden_reason,
                               statement.start_offset);
      report.issue.detail = "classified command: " + statement.command;
      return report;
    }
  }

  return report;
}

GuardSession::GuardSession(Policy policy)
    : policy_(std::move(policy)),
      client_reader_(WireMode::Startup),
      server_reader_(WireMode::Regular) {}

FeedResult GuardSession::reject(Issue issue) {
  blocked_ = true;
  last_issue_ = std::move(issue);
  return FeedResult{false, false, last_issue_};
}

FeedResult GuardSession::reject(IssueCode code, std::string message, size_t offset) {
  return reject(make_issue(code, std::move(message), offset));
}

FeedResult GuardSession::feed_client(const std::vector<uint8_t>& data) {
  return feed_client(data.data(), data.size());
}

FeedResult GuardSession::feed_server(const std::vector<uint8_t>& data) {
  return feed_server(data.data(), data.size());
}

FeedResult GuardSession::feed_client(const uint8_t* data, size_t size) {
  if (blocked_) {
    return FeedResult{false, false, last_issue_};
  }
  if (data == nullptr || size == 0) {
    return FeedResult{};
  }
  if (phase_ == Phase::AwaitingSslResponse) {
    return reject(IssueCode::UnexpectedClientBytesBeforeSecurityResponse,
                  "client sent bytes after SSLRequest before the server SSL response");
  }
  if (phase_ == Phase::AwaitingGssResponse) {
    return reject(IssueCode::UnexpectedClientBytesBeforeSecurityResponse,
                  "client sent bytes after GSSENCRequest before the server GSS response");
  }

  if (phase_ == Phase::Initial && client_reader_.buffered_bytes() == 0U && size > 0U &&
      is_known_frontend_frame_type(static_cast<char>(data[0]))) {
    client_reader_.set_mode(WireMode::Regular);
  }

  client_reader_.append(data, size);
  while (true) {
    Frame frame;
    Issue issue;
    const ReadStatus status = client_reader_.next_frame(frame, issue);
    if (status == ReadStatus::NeedMore) {
      FeedResult result;
      result.needs_more = true;
      return result;
    }
    if (status == ReadStatus::Malformed) {
      return reject(std::move(issue));
    }
    if (!handle_client_frame(frame)) {
      return FeedResult{false, false, last_issue_};
    }
    if (phase_ == Phase::AwaitingSslResponse || phase_ == Phase::AwaitingGssResponse) {
      if (client_reader_.buffered_bytes() != 0U) {
        return reject(IssueCode::UnexpectedClientBytesBeforeSecurityResponse,
                      "SSL/GSS request frame was coalesced with unencrypted following bytes");
      }
    }
  }
}

FeedResult GuardSession::feed_server(const uint8_t* data, size_t size) {
  if (blocked_) {
    return FeedResult{false, false, last_issue_};
  }
  if (data == nullptr || size == 0) {
    return FeedResult{};
  }
  if (phase_ == Phase::AwaitingSslResponse) {
    if (!handle_ssl_response(data, size)) {
      return FeedResult{false, false, last_issue_};
    }
    return FeedResult{};
  }
  if (phase_ == Phase::AwaitingGssResponse) {
    if (!handle_gss_response(data, size)) {
      return FeedResult{false, false, last_issue_};
    }
    return FeedResult{};
  }

  server_reader_.append(data, size);
  while (true) {
    Frame frame;
    Issue issue;
    const ReadStatus status = server_reader_.next_frame(frame, issue);
    if (status == ReadStatus::NeedMore) {
      FeedResult result;
      result.needs_more = true;
      return result;
    }
    if (status == ReadStatus::Malformed) {
      return reject(std::move(issue));
    }
    if (!handle_server_frame(frame)) {
      return FeedResult{false, false, last_issue_};
    }
  }
}

void GuardSession::set_tenant(std::string tenant) { tenant_ = std::move(tenant); }

const std::string& GuardSession::tenant() const noexcept { return tenant_; }

void GuardSession::set_tls_channel_binding(TlsChannelBinding binding) {
  tls_binding_ = std::move(binding);
}

void GuardSession::notify_tls_established(std::vector<uint8_t> server_end_point_sha256) {
  tls_binding_.tls_active = true;
  if (!server_end_point_sha256.empty()) {
    tls_binding_.server_end_point_sha256 = std::move(server_end_point_sha256);
  }
  phase_ = Phase::AwaitingStartup;
  client_reader_.set_mode(WireMode::Startup);
}

void GuardSession::notify_tls_negotiation_failed() { phase_ = Phase::Failed; }

Phase GuardSession::phase() const noexcept { return phase_; }

bool GuardSession::blocked() const noexcept { return blocked_; }

const Issue& GuardSession::last_issue() const noexcept { return last_issue_; }

const StartupRequest& GuardSession::startup_request() const noexcept { return startup_; }

bool GuardSession::authentication_ok() const noexcept { return authentication_ok_; }

bool GuardSession::ready_for_query() const noexcept { return ready_for_query_; }

size_t GuardSession::prepared_statement_count() const noexcept {
  return prepared_statements_.size();
}

size_t GuardSession::portal_count() const noexcept { return portals_.size(); }

bool GuardSession::has_prepared_statement(const std::string& name) const {
  return prepared_statements_.find(name) != prepared_statements_.end();
}

bool GuardSession::has_portal(const std::string& name) const {
  return portals_.find(name) != portals_.end();
}

std::string GuardSession::payload_c_string(const std::vector<uint8_t>& payload,
                                          size_t& offset, Issue& issue,
                                          IssueCode code) const {
  std::string result;
  if (!read_c_string(payload, offset, result)) {
    issue = make_issue(code, "expected a NUL-terminated protocol string", offset);
  }
  return result;
}

bool GuardSession::handle_ssl_response(const uint8_t* data, size_t size) {
  if (size != 1U) {
    reject(IssueCode::InvalidSecurityResponseByte,
           "server SSLRequest response must be exactly one byte: 'S' or 'N'");
    return false;
  }
  const char response = static_cast<char>(data[0]);
  if (response != 'S' && response != 'N') {
    reject(IssueCode::InvalidSecurityResponseByte,
           "server SSLRequest response must be 'S' or 'N'");
    return false;
  }

  if (response == 'S') {
    tls_binding_.tls_active = true;
  } else {
    tls_binding_ = TlsChannelBinding{};
    if (policy_.authentication.require_tls) {
      reject(IssueCode::TlsRequiredButNotNegotiated,
             "policy requires TLS but server rejected SSLRequest with 'N'");
      return false;
    }
  }
  phase_ = Phase::AwaitingStartup;
  client_reader_.set_mode(WireMode::Startup);
  return true;
}

bool GuardSession::handle_gss_response(const uint8_t* data, size_t size) {
  if (size != 1U) {
    reject(IssueCode::InvalidSecurityResponseByte,
           "server GSSENCRequest response must be exactly one byte: 'G' or 'N'");
    return false;
  }
  const char response = static_cast<char>(data[0]);
  if (response != 'G' && response != 'N') {
    reject(IssueCode::InvalidSecurityResponseByte,
           "server GSSENCRequest response must be 'G' or 'N'");
    return false;
  }
  phase_ = Phase::AwaitingStartup;
  client_reader_.set_mode(WireMode::Startup);
  return true;
}

bool GuardSession::handle_client_frame(Frame& frame) {
  if (frame.mode == WireMode::Startup) {
    return handle_startup_frame(frame);
  }
  return handle_regular_client_frame(frame);
}

bool GuardSession::handle_startup_frame(Frame& frame) {
  if (phase_ == Phase::Cancelled) {
    reject(IssueCode::ProtocolStateViolation, "CancelRequest connection is terminal");
    return false;
  }

  Issue parse_issue;
  StartupRequest request;
  if (!parse_startup_request(frame, request, parse_issue)) {
    reject(std::move(parse_issue));
    return false;
  }
  startup_ = std::move(request);

  switch (startup_.kind) {
    case StartupRequest::Kind::SslRequest:
      if (phase_ != Phase::Initial) {
        reject(IssueCode::ProtocolStateViolation, "SSLRequest is only valid as the first client frame");
        return false;
      }
      phase_ = Phase::AwaitingSslResponse;
      return true;

    case StartupRequest::Kind::GssEncRequest:
      if (phase_ != Phase::Initial) {
        reject(IssueCode::ProtocolStateViolation, "GSSENCRequest is only valid as the first client frame");
        return false;
      }
      if (!policy_.allow_gssenc_request) {
        reject(IssueCode::ProtocolStateViolation, "GSSENCRequest is disabled by policy");
        return false;
      }
      phase_ = Phase::AwaitingGssResponse;
      return true;

    case StartupRequest::Kind::CancelRequest:
      if (phase_ != Phase::Initial) {
        reject(IssueCode::ProtocolStateViolation, "CancelRequest is only valid on a new cancellation connection");
        return false;
      }
      phase_ = Phase::Cancelled;
      return true;

    case StartupRequest::Kind::StartupMessage:
      if (phase_ != Phase::Initial && phase_ != Phase::AwaitingStartup) {
        reject(IssueCode::DuplicateStartupMessage,
               "StartupMessage received outside startup negotiation");
        return false;
      }
      if (policy_.authentication.require_tls && !tls_binding_.tls_active) {
        reject(IssueCode::TlsRequiredButNotNegotiated,
               "policy requires TLS before PostgreSQL StartupMessage");
        return false;
      }
      phase_ = Phase::Authenticating;
      authentication_ok_ = false;
      ready_for_query_ = false;
      server_authentication_seen_ = false;
      server_sasl_mechanisms_.clear();
      selected_sasl_mechanism_.clear();
      sasl_gs2_flag_.clear();
      client_reader_.set_mode(WireMode::Regular);
      return true;

    case StartupRequest::Kind::Unknown:
      reject(IssueCode::InvalidStartupCode, "unknown startup request kind");
      return false;
  }
  return false;
}

bool GuardSession::handle_regular_client_frame(Frame& frame) {
  const char type = frame.type;
  const bool authenticated = authentication_ok_ && ready_for_query_;

  if (!authenticated) {
    if (type == 'Q' || type == 'P' || type == 'B' || type == 'E' || type == 'd') {
      reject(IssueCode::UnauthenticatedClientMessage,
             std::string("client message '") + frame_type_name(type) +
                 "' is forbidden before AuthenticationOk and ReadyForQuery");
      return false;
    }
    if (type == 'p') {
      return handle_client_password(frame);
    }
    if (type == 'X') {
      client_terminated_ = true;
      return true;
    }
    if (type == 'S' || type == 'H' || type == 'D') {
      return true;
    }
    reject(IssueCode::ProtocolStateViolation,
           std::string("unexpected client message '") + frame_type_name(type) +
               "' during authentication");
    return false;
  }

  switch (type) {
    case 'Q':
      return handle_query(frame);
    case 'P':
      return handle_parse(frame);
    case 'B':
      return handle_bind(frame);
    case 'E':
      return handle_execute(frame);
    case 'C':
      return handle_close(frame);
    case 'S':
      return handle_sync(frame);
    case 'd':
      return handle_copy_data(frame);
    case 'c':
      copy_in_active_ = false;
      return true;
    case 'f':
      copy_in_active_ = false;
      return true;
    case 'X':
      client_terminated_ = true;
      return true;
    case 'H':
    case 'D':
    case 'F':
      return true;
    case 'p':
      return handle_client_password(frame);
    default:
      reject(IssueCode::ProtocolStateViolation,
             std::string("unsupported or invalid client frame type '") +
                 frame_type_name(type) + "'");
      return false;
  }
}

bool GuardSession::handle_server_frame(Frame& frame) {
  switch (frame.type) {
    case 'R':
      return handle_authentication(frame);
    case 'Z':
      return handle_ready_for_query(frame);
    case 'G':
      copy_in_active_ = true;
      copy_out_active_ = false;
      return true;
    case 'H':
      copy_out_active_ = true;
      copy_in_active_ = false;
      return true;
    case 'c':
      copy_in_active_ = false;
      copy_out_active_ = false;
      return true;
    case 'E':
    case 'N':
    case 'S':
    case 'K':
    case 'T':
    case 'D':
    case 'C':
    case 'I':
    case 'A':
    case '1':
    case '2':
    case '3':
    case 'n':
    case 'W':
    case 'd':
      return true;
    default:
      return true;
  }
}

bool GuardSession::handle_authentication(const Frame& frame) {
  if (frame.payload.size() < 4U) {
    reject(IssueCode::ProtocolStateViolation, "Authentication frame is too short");
    return false;
  }
  const uint32_t auth_type = read_be32(frame.payload.data());
  server_authentication_seen_ = true;
  phase_ = Phase::Authenticating;

  switch (auth_type) {
    case 0:  // AuthenticationOk
      authentication_ok_ = true;
      phase_ = ready_for_query_ ? Phase::Ready : Phase::AwaitingReadyForQuery;
      return true;

    case 3:  // AuthenticationCleartextPassword
      if (policy_.authentication.reject_cleartext_password) {
        reject(IssueCode::WeakAuthenticationCleartext,
               "server requested cleartext password authentication, which is forbidden");
        return false;
      }
      return true;

    case 5:  // AuthenticationMD5Password
      if (frame.payload.size() < 8U) {
        reject(IssueCode::MalformedStartupMessage,
               "AuthenticationMD5Password must include a 4-byte salt");
        return false;
      }
      if (policy_.authentication.reject_md5_password) {
        reject(IssueCode::WeakAuthenticationMd5,
               "server requested MD5 password authentication, which is forbidden for SCRAM-only policy");
        return false;
      }
      return true;

    case 10:  // AuthenticationSASL
      return validate_sasl_offer(frame.payload);

    case 11:  // AuthenticationSASLContinue
    case 12:  // AuthenticationSASLFinal
      return true;

    default:
      if (policy_.authentication.reject_unsupported_authentication) {
        reject(IssueCode::UnsupportedAuthenticationMethod,
               "server requested unsupported PostgreSQL authentication method " +
                   std::to_string(auth_type));
        return false;
      }
      return true;
  }
}

bool GuardSession::handle_ready_for_query(const Frame& frame) {
  if (frame.payload.empty()) {
    reject(IssueCode::ProtocolStateViolation, "ReadyForQuery must contain one status byte");
    return false;
  }
  const char status = static_cast<char>(frame.payload[0]);
  if (status != 'I' && status != 'T' && status != 'E') {
    reject(IssueCode::ProtocolStateViolation, "invalid ReadyForQuery status byte");
    return false;
  }
  if (status == 'E') {
    phase_ = Phase::Failed;
    return true;
  }
  ready_for_query_ = true;
  phase_ = authentication_ok_ ? Phase::Ready : Phase::AwaitingReadyForQuery;
  return true;
}

bool GuardSession::validate_sasl_offer(const std::vector<uint8_t>& payload) {
  size_t offset = 4;  // Skip authentication request type.
  std::vector<std::string> offered;

  while (offset < payload.size()) {
    Issue string_issue;
    std::string mechanism = payload_c_string(
        payload, offset, string_issue, IssueCode::UnsupportedSaslMechanism);
    if (string_issue.code != IssueCode::None) {
      reject(std::move(string_issue));
      return false;
    }
    if (mechanism.empty()) {
      break;
    }
    offered.push_back(mechanism);
    const auto allowed = std::find(policy_.authentication.allowed_sasl_mechanisms.begin(),
                                   policy_.authentication.allowed_sasl_mechanisms.end(),
                                   mechanism);
    if (allowed == policy_.authentication.allowed_sasl_mechanisms.end()) {
      reject(IssueCode::UnsupportedSaslMechanism,
             "SASL mechanism '" + mechanism + "' is not in the SCRAM-SHA-256 allowlist");
      return false;
    }
  }

  if (offered.empty()) {
    reject(IssueCode::UnsupportedSaslMechanism, "AuthenticationSASL offered no mechanisms");
    return false;
  }
  server_sasl_mechanisms_ = std::move(offered);
  return true;
}

bool GuardSession::handle_client_password(const Frame& frame) {
  if (phase_ != Phase::Authenticating) {
    reject(IssueCode::ProtocolStateViolation,
           "client PasswordMessage received outside authentication negotiation");
    return false;
  }
  if (server_sasl_mechanisms_.empty()) {
    reject(IssueCode::ProtocolStateViolation,
           "client PasswordMessage received without a negotiated SASL offer");
    return false;
  }

  if (selected_sasl_mechanism_.empty()) {
    size_t offset = 0;
    Issue string_issue;
    const std::string mechanism = payload_c_string(
        frame.payload, offset, string_issue, IssueCode::SaslMechanismSelectionMismatch);
    if (string_issue.code != IssueCode::None) {
      reject(std::move(string_issue));
      return false;
    }
    if (offset + 4U > frame.payload.size()) {
      reject(IssueCode::SaslMechanismSelectionMismatch,
             "SASLInitialResponse length field is truncated");
      return false;
    }
    const int32_t response_length =
        static_cast<int32_t>(read_be32(frame.payload.data() + offset));
    offset += 4;
    if (response_length < 0 ||
        static_cast<size_t>(response_length) > frame.payload.size() - offset) {
      reject(IssueCode::SaslMechanismSelectionMismatch,
             "SASLInitialResponse length is inconsistent with the frame");
      return false;
    }
    if (offset + static_cast<size_t>(response_length) != frame.payload.size()) {
      reject(IssueCode::SaslMechanismSelectionMismatch,
               "SASLInitialResponse contains trailing bytes after the response");
      return false;
    }

    const auto offered = std::find(server_sasl_mechanisms_.begin(),
                                  server_sasl_mechanisms_.end(), mechanism);
    const auto allowed = std::find(policy_.authentication.allowed_sasl_mechanisms.begin(),
                                   policy_.authentication.allowed_sasl_mechanisms.end(),
                                   mechanism);
    if (offered == server_sasl_mechanisms_.end() ||
        allowed == policy_.authentication.allowed_sasl_mechanisms.end()) {
      reject(IssueCode::SaslMechanismSelectionMismatch,
             "client selected non-allowed or unoffered SASL mechanism '" + mechanism + "'");
      return false;
    }

    selected_sasl_mechanism_ = mechanism;
    std::vector<uint8_t> initial_response(
        frame.payload.begin() + static_cast<std::ptrdiff_t>(offset),
        frame.payload.begin() +
            static_cast<std::ptrdiff_t>(offset + static_cast<size_t>(response_length)));
    return validate_scram_channel_binding(mechanism, initial_response);
  }

  return validate_scram_channel_binding(selected_sasl_mechanism_, frame.payload);
}

bool GuardSession::validate_scram_channel_binding(const std::string& mechanism,
                                                 const std::vector<uint8_t>& message) {
  const std::string text(reinterpret_cast<const char*>(message.data()), message.size());

  if (text.rfind("c=", 0) == 0) {
    if (sasl_gs2_flag_.empty()) {
      reject(IssueCode::SaslChannelBindingMismatch,
             "SCRAM client-final message has no preceding GS2 channel-binding header");
      return false;
    }
    const size_t comma = text.find(',', 2);
    const std::string encoded_binding =
        text.substr(2, comma == std::string::npos ? std::string::npos : comma - 2);
    bool decoded_valid = false;
    const std::vector<uint8_t> binding = base64_decode(encoded_binding, decoded_valid);
    if (!decoded_valid || binding.size() < sasl_gs2_flag_.size()) {
      reject(IssueCode::SaslChannelBindingMismatch, "invalid SCRAM channel-binding attribute");
      return false;
    }
    const std::string decoded_header(reinterpret_cast<const char*>(binding.data()),
                                     sasl_gs2_flag_.size());
    if (decoded_header != sasl_gs2_flag_) {
      reject(IssueCode::SaslChannelBindingMismatch,
             "SCRAM channel-binding GS2 header does not match the selected mechanism");
      return false;
    }
    if (mechanism == "SCRAM-SHA-256-PLUS") {
      if (!tls_binding_.tls_active) {
        reject(IssueCode::SaslChannelBindingMissing,
               "SCRAM-SHA-256-PLUS requires an active TLS channel");
        return false;
      }
      const std::vector<uint8_t> certificate_hash(
          binding.begin() + static_cast<std::ptrdiff_t>(sasl_gs2_flag_.size()),
          binding.end());
      if (policy_.authentication.verify_scram_plus_channel_binding) {
        if (tls_binding_.server_end_point_sha256.empty()) {
          reject(IssueCode::SaslChannelBindingMissing,
                 "TLS layer did not provide tls-server-end-point certificate hash");
          return false;
        }
        if (certificate_hash != tls_binding_.server_end_point_sha256) {
          reject(IssueCode::SaslChannelBindingMismatch,
                 "SCRAM channel binding certificate hash does not match TLS endpoint");
          return false;
        }
      }
    }
    return true;
  }

  const size_t first_comma = text.find(',');
  if (first_comma == std::string::npos) {
    reject(IssueCode::SaslChannelBindingMismatch, "malformed SCRAM GS2 header");
    return false;
  }
  const std::string cb_flag = text.substr(0, first_comma);
  const size_t second_comma = text.find(',', first_comma + 1);
  if (second_comma == std::string::npos) {
    reject(IssueCode::SaslChannelBindingMismatch, "malformed SCRAM GS2 header authorization field");
    return false;
  }
  sasl_gs2_flag_ = text.substr(0, second_comma + 1);

  if (mechanism == "SCRAM-SHA-256-PLUS") {
    if (!tls_binding_.tls_active) {
      reject(IssueCode::SaslChannelBindingMissing,
             "SCRAM-SHA-256-PLUS selected without TLS");
      return false;
    }
    if (cb_flag != "p=tls-server-end-point") {
      reject(IssueCode::SaslChannelBindingMismatch,
             "SCRAM-SHA-256-PLUS must use p=tls-server-end-point channel binding");
      return false;
    }
  } else if (cb_flag != "n") {
    reject(IssueCode::SaslChannelBindingMismatch,
           "non-PLUS SCRAM mechanism must use the 'n' GS2 channel-binding flag");
    return false;
  }
  return true;
}

bool GuardSession::validate_sql_text(const std::string& sql, SqlReport* report) {
  SqlReport local_report = inspect_sql(sql, policy_);
  if (report != nullptr) {
    *report = local_report;
  }
  if (!local_report.accepted) {
    reject(local_report.issue);
    return false;
  }
  return true;
}

bool GuardSession::handle_query(const Frame& frame) {
  size_t offset = 0;
  Issue string_issue;
  const std::string sql = payload_c_string(
      frame.payload, offset, string_issue, IssueCode::InvalidClientFrame);
  if (string_issue.code != IssueCode::None) {
    reject(std::move(string_issue));
    return false;
  }
  if (offset != frame.payload.size()) {
    reject(IssueCode::InvalidClientFrame, "Query payload contains bytes after its NUL terminator");
    return false;
  }
  return validate_sql_text(sql);
}

bool GuardSession::handle_parse(const Frame& frame) {
  size_t offset = 0;
  Issue string_issue;
  const std::string statement_name = payload_c_string(
      frame.payload, offset, string_issue, IssueCode::InvalidParseMessage);
  if (string_issue.code != IssueCode::None) {
    reject(std::move(string_issue));
    return false;
  }
  const std::string sql = payload_c_string(
      frame.payload, offset, string_issue, IssueCode::InvalidParseMessage);
  if (string_issue.code != IssueCode::None) {
    reject(std::move(string_issue));
    return false;
  }
  if (offset + 2U > frame.payload.size()) {
    reject(IssueCode::InvalidParseMessage, "Parse is missing parameter type count");
    return false;
  }
  const uint16_t declared_type_count = read_be16(frame.payload.data() + offset);
  offset += 2;

  const size_t type_bytes = static_cast<size_t>(declared_type_count) * 4U;
  if (offset + type_bytes > frame.payload.size()) {
    reject(IssueCode::InvalidParseMessage, "Parse parameter type OID array is truncated");
    return false;
  }
  std::vector<uint32_t> parameter_oids;
  parameter_oids.reserve(declared_type_count);
  for (uint16_t i = 0; i < declared_type_count; ++i) {
    parameter_oids.push_back(read_be32(frame.payload.data() + offset));
    offset += 4;
  }
  if (offset != frame.payload.size()) {
    reject(IssueCode::InvalidParseMessage, "Parse payload has trailing bytes after parameter OIDs");
    return false;
  }

  SqlReport sql_report;
  if (!validate_sql_text(sql, &sql_report)) {
    return false;
  }

  const auto existing = prepared_statements_.find(statement_name);
  if (existing != prepared_statements_.end() &&
      policy_.extended_query.enforce_tenant_isolation &&
      existing->second.tenant != tenant_) {
    reject(IssueCode::PreparedStatementTenantMismatch,
           "prepared statement '" + statement_name + "' belongs to another tenant");
    return false;
  }

  if (policy_.extended_query.enforce_parameter_consistency &&
      declared_type_count != 0U &&
      static_cast<size_t>(declared_type_count) != sql_report.parameter_count) {
    reject(IssueCode::ParameterCountMismatch,
           "Parse declares " + std::to_string(declared_type_count) +
               " parameter types but SQL references " +
               std::to_string(sql_report.parameter_count) + " parameter slots");
    return false;
  }

  PreparedStatement statement;
  statement.name = statement_name;
  statement.sql = sql;
  statement.tenant = tenant_;
  statement.declared_parameter_types = declared_type_count;
  statement.parameter_oids = std::move(parameter_oids);
  statement.sql_parameter_count = sql_report.parameter_count;
  statement.validated_sql = true;
  prepared_statements_[statement_name] = std::move(statement);
  return true;
}

bool GuardSession::handle_bind(const Frame& frame) {
  size_t offset = 0;
  Issue string_issue;
  const std::string portal_name = payload_c_string(
      frame.payload, offset, string_issue, IssueCode::InvalidBindMessage);
  if (string_issue.code != IssueCode::None) {
    reject(std::move(string_issue));
    return false;
  }
  const std::string statement_name = payload_c_string(
      frame.payload, offset, string_issue, IssueCode::InvalidBindMessage);
  if (string_issue.code != IssueCode::None) {
    reject(std::move(string_issue));
    return false;
  }

  if (offset + 2U > frame.payload.size()) {
    reject(IssueCode::InvalidBindMessage, "Bind is missing parameter format code count");
    return false;
  }
  const uint16_t parameter_format_count = read_be16(frame.payload.data() + offset);
  offset += 2;

  std::vector<int16_t> parameter_formats;
  parameter_formats.reserve(parameter_format_count);
  for (uint16_t i = 0; i < parameter_format_count; ++i) {
    if (offset + 2U > frame.payload.size()) {
      reject(IssueCode::FormatCodeMismatch, "parameter format code array is truncated");
      return false;
    }
    const int16_t format = static_cast<int16_t>(read_be16(frame.payload.data() + offset));
    offset += 2;
    if (format != 0 && format != 1) {
      reject(IssueCode::FormatCodeMismatch, "parameter format code must be 0 (text) or 1 (binary)");
      return false;
    }
    parameter_formats.push_back(format);
  }

  if (offset + 2U > frame.payload.size()) {
    reject(IssueCode::InvalidBindMessage, "Bind is missing parameter value count");
    return false;
  }
  const uint16_t parameter_value_count = read_be16(frame.payload.data() + offset);
  offset += 2;

  for (uint16_t i = 0; i < parameter_value_count; ++i) {
    if (offset + 4U > frame.payload.size()) {
      reject(IssueCode::InvalidBindMessage, "parameter value length is truncated");
      return false;
    }
    const int32_t value_length = static_cast<int32_t>(read_be32(frame.payload.data() + offset));
    offset += 4;
    if (value_length < -1) {
      reject(IssueCode::InvalidBindMessage, "invalid parameter value length");
      return false;
    }
    if (value_length == -1) {
      continue;
    }
    const size_t length = static_cast<size_t>(value_length);
    if (length > frame.payload.size() - offset) {
      reject(IssueCode::InvalidBindMessage, "parameter value extends beyond Bind frame");
      return false;
    }
    offset += length;
  }

  if (offset + 2U > frame.payload.size()) {
    reject(IssueCode::InvalidBindMessage, "Bind is missing result format code count");
    return false;
  }
  const uint16_t result_format_count = read_be16(frame.payload.data() + offset);
  offset += 2;
  std::vector<int16_t> result_formats;
  result_formats.reserve(result_format_count);
  for (uint16_t i = 0; i < result_format_count; ++i) {
    if (offset + 2U > frame.payload.size()) {
      reject(IssueCode::FormatCodeMismatch, "result format code array is truncated");
      return false;
    }
    const int16_t format = static_cast<int16_t>(read_be16(frame.payload.data() + offset));
    offset += 2;
    if (format != 0 && format != 1) {
      reject(IssueCode::FormatCodeMismatch, "result format code must be 0 (text) or 1 (binary)");
      return false;
    }
    result_formats.push_back(format);
  }
  if (offset != frame.payload.size()) {
    reject(IssueCode::InvalidBindMessage, "Bind payload has trailing bytes");
    return false;
  }

  const auto statement = prepared_statements_.find(statement_name);
  if (statement == prepared_statements_.end()) {
    reject(IssueCode::UnknownPreparedStatement,
           "Bind references unknown prepared statement '" + statement_name + "'");
    return false;
  }
  if (policy_.extended_query.enforce_tenant_isolation &&
      statement->second.tenant != tenant_) {
    reject(IssueCode::PreparedStatementTenantMismatch,
           "Bind references prepared statement '" + statement_name +
               "' owned by another tenant");
    return false;
  }
  const auto existing_portal = portals_.find(portal_name);
  if (existing_portal != portals_.end() &&
      policy_.extended_query.enforce_tenant_isolation &&
      existing_portal->second.tenant != tenant_) {
    reject(IssueCode::PortalTenantMismatch,
           "portal '" + portal_name + "' already belongs to another tenant");
    return false;
  }
  if (parameter_format_count > 1U &&
      static_cast<size_t>(parameter_format_count) != parameter_value_count) {
    reject(IssueCode::FormatCodeMismatch,
           "Bind parameter format count must be 0, 1, or equal to parameter value count");
    return false;
  }
  if (policy_.extended_query.enforce_parameter_consistency) {
    const size_t expected_from_parse = statement->second.sql_parameter_count;
    if (static_cast<size_t>(parameter_value_count) != expected_from_parse) {
      reject(IssueCode::ParameterCountMismatch,
             "Bind supplies " + std::to_string(parameter_value_count) +
                 " parameter values but Parse SQL declares " +
                 std::to_string(expected_from_parse) + " parameter slots");
      return false;
    }
    if (statement->second.declared_parameter_types != 0U &&
        static_cast<size_t>(statement->second.declared_parameter_types) !=
            parameter_value_count) {
      reject(IssueCode::ParameterCountMismatch,
             "Bind parameter count does not match Parse parameter type declaration");
      return false;
    }
  }

  Portal portal;
  portal.name = portal_name;
  portal.prepared_statement_name = statement_name;
  portal.tenant = tenant_;
  portal.parameter_value_count = parameter_value_count;
  portal.parameter_formats = std::move(parameter_formats);
  portal.result_formats = std::move(result_formats);
  portals_[portal_name] = std::move(portal);
  return true;
}

bool GuardSession::handle_execute(const Frame& frame) {
  size_t offset = 0;
  Issue string_issue;
  const std::string portal_name = payload_c_string(
      frame.payload, offset, string_issue, IssueCode::InvalidExecuteMessage);
  if (string_issue.code != IssueCode::None) {
    reject(std::move(string_issue));
    return false;
  }
  if (offset + 4U != frame.payload.size()) {
    reject(IssueCode::InvalidExecuteMessage, "Execute must contain portal name and max-rows Int32");
    return false;
  }
  const int32_t max_rows = static_cast<int32_t>(read_be32(frame.payload.data() + offset));
  if (max_rows < 0) {
    reject(IssueCode::InvalidExecuteMessage, "Execute max rows must be non-negative");
    return false;
  }

  const auto portal = portals_.find(portal_name);
  if (portal == portals_.end()) {
    reject(IssueCode::UnknownPortal,
           "Execute references portal '" + portal_name + "' without a successful Bind");
    return false;
  }
  if (policy_.extended_query.enforce_tenant_isolation && portal->second.tenant != tenant_) {
    reject(IssueCode::PortalTenantMismatch,
           "Execute references portal '" + portal_name + "' owned by another tenant");
    return false;
  }
  portal->second.executed = true;
  return true;
}

bool GuardSession::handle_close(const Frame& frame) {
  if (frame.payload.empty()) {
    reject(IssueCode::InvalidCloseMessage, "Close must contain object type and name");
    return false;
  }
  const char object_type = static_cast<char>(frame.payload[0]);
  size_t offset = 1;
  Issue string_issue;
  const std::string name = payload_c_string(
      frame.payload, offset, string_issue, IssueCode::InvalidCloseMessage);
  if (string_issue.code != IssueCode::None) {
    reject(std::move(string_issue));
    return false;
  }
  if (offset != frame.payload.size()) {
    reject(IssueCode::InvalidCloseMessage, "Close payload has trailing bytes");
    return false;
  }

  if (object_type == 'S') {
    const auto statement = prepared_statements_.find(name);
    if (statement != prepared_statements_.end() &&
        policy_.extended_query.enforce_tenant_isolation &&
        statement->second.tenant != tenant_) {
      reject(IssueCode::PreparedStatementTenantMismatch,
             "Close references prepared statement owned by another tenant");
      return false;
    }
    prepared_statements_.erase(name);
    return true;
  }
  if (object_type == 'P') {
    const auto portal = portals_.find(name);
    if (portal != portals_.end() &&
        policy_.extended_query.enforce_tenant_isolation && portal->second.tenant != tenant_) {
      reject(IssueCode::PortalTenantMismatch,
             "Close references portal owned by another tenant");
      return false;
    }
    portals_.erase(name);
    return true;
  }

  reject(IssueCode::InvalidCloseMessage, "Close object type must be 'S' or 'P'");
  return false;
}

bool GuardSession::handle_sync(const Frame& frame) {
  if (!frame.payload.empty()) {
    reject(IssueCode::ProtocolStateViolation, "Sync frame must have an empty payload");
    return false;
  }
  return true;
}

bool GuardSession::handle_copy_data(const Frame& frame) {
  if (!copy_in_active_) {
    reject(IssueCode::UnexpectedCopyData,
           "CopyData received without a server CopyInResponse");
    return false;
  }
  (void)frame;
  return true;
}

}  // namespace pg_guard

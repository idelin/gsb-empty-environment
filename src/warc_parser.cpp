#include "warc/warc.hpp"

#include "digest.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>

namespace warc {

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::InvalidVersionLine: return "invalid-version-line";
    case ErrorCode::MalformedHeader: return "malformed-header";
    case ErrorCode::MissingRequiredHeader: return "missing-required-header";
    case ErrorCode::EmptyRequiredHeader: return "empty-required-header";
    case ErrorCode::DuplicateRequiredHeader: return "duplicate-required-header";
    case ErrorCode::InvalidContentLength: return "invalid-content-length";
    case ErrorCode::ContentLengthOverflow: return "content-length-overflow";
    case ErrorCode::InvalidTimestamp: return "invalid-timestamp";
    case ErrorCode::InvalidDigest: return "invalid-digest";
    case ErrorCode::DigestMismatch: return "digest-mismatch";
    case ErrorCode::TailDelimiterMissing: return "tail-delimiter-missing";
    case ErrorCode::HeaderBlockTooLarge: return "header-block-too-large";
    case ErrorCode::TruncatedStream: return "truncated-stream";
  }
  return "unknown-error";
}

const char* finish_status_name(FinishStatus status) noexcept {
  switch (status) {
    case FinishStatus::Empty: return "empty";
    case FinishStatus::Clean: return "clean";
    case FinishStatus::CompletedWithErrors: return "completed-with-errors";
    case FinishStatus::Truncated: return "truncated";
  }
  return "unknown";
}

std::string to_lower_ascii(std::string_view value) {
  std::string result(value.size(), '\0');
  for (std::size_t i = 0; i < value.size(); ++i) {
    result[i] = static_cast<char>(
        std::tolower(static_cast<unsigned char>(value[i])));
  }
  return result;
}

bool equals_ignore_case(std::string_view left,
                        std::string_view right) noexcept {
  if (left.size() != right.size()) return false;
  for (std::size_t i = 0; i < left.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(left[i])) !=
        std::tolower(static_cast<unsigned char>(right[i]))) {
      return false;
    }
  }
  return true;
}

RecordType classify_record_type(std::string_view type_name) noexcept {
  if (equals_ignore_case(type_name, "warcinfo")) return RecordType::Warcinfo;
  if (equals_ignore_case(type_name, "response")) return RecordType::Response;
  if (equals_ignore_case(type_name, "resource")) return RecordType::Resource;
  if (equals_ignore_case(type_name, "request")) return RecordType::Request;
  if (equals_ignore_case(type_name, "metadata")) return RecordType::Metadata;
  if (equals_ignore_case(type_name, "revisit")) return RecordType::Revisit;
  if (equals_ignore_case(type_name, "conversion")) {
    return RecordType::Conversion;
  }
  if (equals_ignore_case(type_name, "continuation")) {
    return RecordType::Continuation;
  }
  return RecordType::Unknown;
}

bool is_valid_warc_date(std::string_view value) noexcept {
  auto digit_at = [&](std::size_t index) {
    return index < value.size() && value[index] >= '0' &&
           value[index] <= '9';
  };
  if (value.size() < 20) return false;
  static constexpr std::size_t kDigitPositions[] = {
      0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15};
  for (std::size_t position : kDigitPositions) {
    if (!digit_at(position)) return false;
  }
  if (value[4] != '-' || value[7] != '-' ||
      (value[10] != 'T' && value[10] != ' ') || value[13] != ':' ||
      value[16] != ':') {
    return false;
  }

  const int year = (value[0] - '0') * 1000 + (value[1] - '0') * 100 +
                   (value[2] - '0') * 10 + (value[3] - '0');
  const int month = (value[5] - '0') * 10 + (value[6] - '0');
  const int day = (value[8] - '0') * 10 + (value[9] - '0');
  const int hour = (value[11] - '0') * 10 + (value[12] - '0');
  const int minute = (value[14] - '0') * 10 + (value[15] - '0');
  const int second = (value[17] - '0') * 10 + (value[18] - '0');

  if (month < 1 || month > 12 || hour > 23 || minute > 59 || second > 60) {
    return false;
  }
  static constexpr int kDaysInMonth[] = {
      31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int max_day = kDaysInMonth[month - 1];
  const bool leap_year =
      (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
  if (month == 2 && leap_year) max_day = 29;
  return day >= 1 && day <= max_day;
}

namespace {

enum class DecimalParse { Ok, Invalid, Overflow };

DecimalParse parse_decimal_u64(std::string_view text,
                               std::uint64_t& output) noexcept {
  if (text.empty()) return DecimalParse::Invalid;
  std::uint64_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return DecimalParse::Invalid;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) {
      return DecimalParse::Overflow;
    }
    value = value * 10 + digit;
  }
  output = value;
  return DecimalParse::Ok;
}

std::string_view trim_ows(std::string_view text) noexcept {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end &&
         (text[begin] == ' ' || text[begin] == '\t' ||
          text[begin] == '\r' || text[begin] == '\n')) {
    ++begin;
  }
  while (end > begin &&
         (text[end - 1] == ' ' || text[end - 1] == '\t' ||
          text[end - 1] == '\r' || text[end - 1] == '\n')) {
    --end;
  }
  return text.substr(begin, end - begin);
}

bool is_field_token_char(char c) noexcept {
  if (std::isalnum(static_cast<unsigned char>(c))) return true;
  static constexpr std::string_view kTokenPunctuation =
      "!#$%&'*+-.^_`|~";
  return kTokenPunctuation.find(c) != std::string_view::npos;
}

bool valid_field_name(std::string_view name) noexcept {
  if (name.empty()) return false;
  return std::all_of(name.begin(), name.end(), is_field_token_char);
}

struct StartMatch {
  Version version;
  std::uint64_t start_offset;
};

// Matches the complete legal first line "WARC/1.0\r\n" or "WARC/1.1\r\n"
// while scanning recovery bytes. The tiny state is safe across feed boundaries.
class StartLineMatcher {
 public:
  void reset() noexcept {
    matched_ = 0;
    version_ = Version::Warc11;
    start_offset_ = 0;
  }

  bool partial() const noexcept { return matched_ != 0; }
  std::uint64_t start_offset() const noexcept { return start_offset_; }

  std::optional<StartMatch> feed(std::uint8_t byte,
                                std::uint64_t offset) noexcept {
    static constexpr std::string_view kCommonPrefix = "WARC/1.";

    if (matched_ < kCommonPrefix.size()) {
      if (byte == static_cast<std::uint8_t>(kCommonPrefix[matched_])) {
        if (matched_ == 0) start_offset_ = offset;
        ++matched_;
        return std::nullopt;
      }
      matched_ = 0;
      if (byte == 'W') {
        matched_ = 1;
        start_offset_ = offset;
      }
      return std::nullopt;
    }

    if (matched_ == kCommonPrefix.size()) {
      if (byte == '0') {
        version_ = Version::Warc10;
        matched_ = 8;
      } else if (byte == '1') {
        version_ = Version::Warc11;
        matched_ = 8;
      } else {
        reset_after_mismatch(byte, offset);
      }
      return std::nullopt;
    }

    if (matched_ == 8) {
      if (byte == '\r') {
        matched_ = 9;
      } else {
        reset_after_mismatch(byte, offset);
      }
      return std::nullopt;
    }

    if (matched_ == 9) {
      if (byte == '\n') {
        const StartMatch match{version_, start_offset_};
        reset();
        return match;
      }
      reset_after_mismatch(byte, offset);
    }
    return std::nullopt;
  }

 private:
  void reset_after_mismatch(std::uint8_t byte, std::uint64_t offset) noexcept {
    matched_ = 0;
    if (byte == 'W') {
      matched_ = 1;
      start_offset_ = offset;
    }
  }

  std::size_t matched_ = 0;
  Version version_ = Version::Warc11;
  std::uint64_t start_offset_ = 0;
};

}  // namespace

class Parser::Impl {
 public:
  Impl(Events events, Options options)
      : events_(std::move(events)), options_(std::move(options)) {
    digest_.set_enabled(options_.verify_digests);
  }

  void feed(ByteSpan data) {
    if (finished_ || data.empty()) return;

    const std::uint64_t base = total_fed_;
    total_fed_ += static_cast<std::uint64_t>(data.size());
    std::size_t position = 0;

    while (position < data.size()) {
      switch (state_) {
        case State::Version:
          position = handle_version(data, base, position);
          break;
        case State::Header:
          position = handle_header(data, base, position);
          break;
        case State::Payload:
          position = handle_payload(data, position);
          break;
        case State::Tail:
          position = handle_tail(data, base, position);
          break;
        case State::Resync:
          position = handle_resync(data, base, position);
          break;
      }
    }
  }

  FinishResult finish() {
    if (finished_) return last_result_;
    finished_ = true;

    FinishResult result;
    result.bytes_fed = total_fed_;
    result.records_completed = completed_;
    result.error_count = error_count_;

    FinishStatus status;
    if (total_fed_ == 0) {
      status = FinishStatus::Empty;
    } else if (state_ == State::Version && line_buffer_.empty()) {
      status = (error_count_ == 0) ? FinishStatus::Clean
                                   : FinishStatus::CompletedWithErrors;
    } else {
      switch (state_) {
        case State::Version:
          report_error(ParseError{
              ErrorCode::TruncatedStream, line_start_offset_, total_fed_,
              "truncated WARC version line at end of stream"});
          status = FinishStatus::Truncated;
          break;
        case State::Header:
          report_error(ParseError{
              ErrorCode::TruncatedStream, line_start_offset_, total_fed_,
              "truncated WARC header block at end of stream"});
          status = FinishStatus::Truncated;
          break;
        case State::Payload:
          report_error(ParseError{
              ErrorCode::TruncatedStream,
              record_.payload_start_offset + payload_seen_, total_fed_,
              "truncated payload at end of stream"});
          status = FinishStatus::Truncated;
          break;
        case State::Tail:
          report_error(ParseError{
              ErrorCode::TailDelimiterMissing,
              record_.payload_end_offset, total_fed_,
              "missing complete CRLF CRLF record terminator at end of stream"});
          status = FinishStatus::Truncated;
          break;
        case State::Resync:
          if (start_matcher_.partial()) {
            report_error(ParseError{
                ErrorCode::TruncatedStream, start_matcher_.start_offset(),
                total_fed_,
                "truncated WARC start line while recovering"});
            status = FinishStatus::Truncated;
          } else {
            status = FinishStatus::CompletedWithErrors;
          }
          break;
      }
    }

    result.status = status;
    result.error_count = error_count_;
    last_result_ = result;
    if (events_.finish) events_.finish(status);
    return result;
  }

  void reset() {
    finished_ = false;
    total_fed_ = 0;
    completed_ = 0;
    error_count_ = 0;
    state_ = State::Version;
    line_start_offset_ = 0;
    line_buffer_.clear();
    start_matcher_.reset();
    reset_record_state();
    last_result_ = FinishResult{};
  }

  std::uint64_t bytes_fed() const noexcept { return total_fed_; }
  std::uint64_t records_completed() const noexcept { return completed_; }
  std::uint64_t error_count() const noexcept { return error_count_; }
  const Record& current_record() const noexcept { return record_; }

 private:
  enum class State { Version, Header, Payload, Tail, Resync };

  Events events_;
  Options options_;
  State state_ = State::Version;
  bool finished_ = false;
  std::uint64_t total_fed_ = 0;
  std::uint64_t completed_ = 0;
  std::uint64_t error_count_ = 0;

  std::uint64_t line_start_offset_ = 0;
  std::string line_buffer_;
  StartLineMatcher start_matcher_;
  FinishResult last_result_{};

  Record record_;
  detail::DigestVerifier digest_;
  std::string header_name_;
  std::string header_value_;
  std::uint64_t header_field_offset_ = 0;
  bool header_active_ = false;
  bool saw_type_ = false;
  bool saw_record_id_ = false;
  bool saw_date_ = false;
  bool saw_content_length_ = false;
  std::uint64_t header_block_bytes_ = 0;

  std::uint64_t payload_remaining_ = 0;
  std::uint64_t payload_seen_ = 0;
  std::size_t tail_matched_ = 0;

  static std::size_t find_lf(ByteSpan data, std::size_t position) noexcept {
    const void* found = std::memchr(data.data() + position, '\n',
                                    data.size() - position);
    if (found == nullptr) return std::string::npos;
    return static_cast<const std::uint8_t*>(found) - data.data();
  }

  void report_error(const ParseError& error) {
    ++error_count_;
    if (events_.error) events_.error(error);
  }

  void fail_fatal(ErrorCode code, std::uint64_t offset,
                  std::string message,
                  std::uint64_t detail_offset = 0) {
    report_error(ParseError{code, offset, detail_offset, std::move(message)});
    enter_resync();
  }

  void add_record_error(ErrorCode code, std::uint64_t offset,
                        std::string message) {
    ParseError error{code, offset, 0, std::move(message)};
    record_.errors.push_back(error);
    report_error(error);
  }

  void reset_record_state() {
    record_ = Record{};
    digest_.reset();
    digest_.set_enabled(options_.verify_digests);
    header_name_.clear();
    header_value_.clear();
    header_field_offset_ = 0;
    header_active_ = false;
    saw_type_ = false;
    saw_record_id_ = false;
    saw_date_ = false;
    saw_content_length_ = false;
    header_block_bytes_ = 0;
    payload_remaining_ = 0;
    payload_seen_ = 0;
    tail_matched_ = 0;
  }

  void enter_resync() {
    state_ = State::Resync;
    start_matcher_.reset();
    line_buffer_.clear();
    reset_record_state();
  }

  void begin_record(Version version, std::uint64_t start_offset,
                    std::uint64_t after_version_offset) {
    reset_record_state();
    record_.version = version;
    record_.start_offset = start_offset;
    record_.version_end_offset = after_version_offset;
    state_ = State::Header;
    line_start_offset_ = after_version_offset;
    line_buffer_.clear();
  }

  std::size_t handle_version(ByteSpan data, std::uint64_t base,
                              std::size_t position) {
    static constexpr std::size_t kMaximumVersionLineBytes = 128;
    const std::size_t lf = find_lf(data, position);
    const std::size_t segment_length =
        (lf == std::string::npos ? data.size() : lf) - position;

    if (line_buffer_.size() + segment_length > kMaximumVersionLineBytes) {
      fail_fatal(ErrorCode::InvalidVersionLine, line_start_offset_,
                 "invalid or oversized WARC version start line");
      return lf == std::string::npos ? data.size() : lf + 1;
    }

    if (lf == std::string::npos) {
      line_buffer_.append(reinterpret_cast<const char*>(data.data() + position),
                          data.size() - position);
      return data.size();
    }

    line_buffer_.append(reinterpret_cast<const char*>(data.data() + position),
                        lf - position);
    const std::size_t next_position = lf + 1;
    const std::uint64_t lf_offset = base + lf;

    std::string line;
    line.swap(line_buffer_);
    const bool crlf = !line.empty() && line.back() == '\r';
    if (crlf) line.pop_back();

    if (options_.strict_crlf && !crlf) {
      fail_fatal(ErrorCode::InvalidVersionLine, line_start_offset_,
                 "WARC version line must be terminated by CRLF");
      return next_position;
    }

    Version version;
    if (line == "WARC/1.0") {
      version = Version::Warc10;
    } else if (line == "WARC/1.1") {
      version = Version::Warc11;
    } else {
      fail_fatal(ErrorCode::InvalidVersionLine, line_start_offset_,
                 "unsupported WARC version; expected WARC/1.0 or WARC/1.1");
      return next_position;
    }

    begin_record(version, line_start_offset_, lf_offset + 1);
    return next_position;
  }

  std::size_t handle_header(ByteSpan data, std::uint64_t base,
                            std::size_t position) {
    const std::size_t lf = find_lf(data, position);
    const std::size_t segment_length =
        (lf == std::string::npos ? data.size() : lf) - position;

    if (line_buffer_.size() + segment_length >
        options_.max_physical_header_line_bytes) {
      fail_fatal(ErrorCode::HeaderBlockTooLarge, line_start_offset_,
                 "physical WARC header line exceeds configured limit");
      return lf == std::string::npos ? data.size() : lf + 1;
    }

    if (lf == std::string::npos) {
      line_buffer_.append(reinterpret_cast<const char*>(data.data() + position),
                          data.size() - position);
      return data.size();
    }

    line_buffer_.append(reinterpret_cast<const char*>(data.data() + position),
                        lf - position);
    const std::size_t next_position = lf + 1;
    const std::uint64_t lf_offset = base + lf;
    const std::uint64_t line_offset = line_start_offset_;

    std::string line;
    line.swap(line_buffer_);
    const bool crlf = !line.empty() && line.back() == '\r';
    if (crlf) line.pop_back();
    header_block_bytes_ += line.size() + (crlf ? 2U : 1U);

    if (header_block_bytes_ > options_.max_header_block_bytes) {
      fail_fatal(ErrorCode::HeaderBlockTooLarge, line_offset,
                 "WARC header block exceeds configured memory limit");
      return next_position;
    }

    if (options_.strict_crlf && !crlf) {
      fail_fatal(ErrorCode::MalformedHeader, line_offset,
                 "WARC header line must be terminated by CRLF");
      return next_position;
    }

    if (line.empty()) {
      finish_headers(lf_offset + 1, line_offset);
      return next_position;
    }

    if (line[0] == ' ' || line[0] == '\t') {
      if (!header_active_) {
        fail_fatal(ErrorCode::MalformedHeader, line_offset,
                   "folded header continuation without a field");
        return next_position;
      }
      append_folded_header(line);
    } else {
      if (!finalize_current_header()) return next_position;
      if (!parse_new_header_line(line, line_offset)) return next_position;
    }

    line_start_offset_ = lf_offset + 1;
    return next_position;
  }

  void append_folded_header(std::string_view physical_line) {
    const std::string_view content = trim_ows(physical_line);
    if (header_value_.empty()) {
      header_value_.append(content);
      return;
    }
    if (header_value_.back() != ' ' && header_value_.back() != '\t') {
      header_value_.push_back(' ');
    }
    header_value_.append(content);
  }

  bool parse_new_header_line(std::string_view line,
                              std::uint64_t offset) {
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
      fail_fatal(ErrorCode::MalformedHeader, offset,
                 "WARC header field requires a colon");
      return false;
    }

    std::string name(line.substr(0, colon));
    if (!valid_field_name(name)) {
      fail_fatal(ErrorCode::MalformedHeader, offset,
                 "invalid WARC header field name");
      return false;
    }

    std::string value(trim_ows(line.substr(colon + 1)));
    const std::string lower_name = to_lower_ascii(name);

    if (lower_name == "warc-type") {
      if (saw_type_) {
        fail_fatal(ErrorCode::DuplicateRequiredHeader, offset,
                   "duplicate mandatory WARC-Type header");
        return false;
      }
      saw_type_ = true;
    } else if (lower_name == "warc-record-id") {
      if (saw_record_id_) {
        fail_fatal(ErrorCode::DuplicateRequiredHeader, offset,
                   "duplicate mandatory WARC-Record-ID header");
        return false;
      }
      saw_record_id_ = true;
    } else if (lower_name == "warc-date") {
      if (saw_date_) {
        fail_fatal(ErrorCode::DuplicateRequiredHeader, offset,
                   "duplicate mandatory WARC-Date header");
        return false;
      }
      saw_date_ = true;
    } else if (lower_name == "content-length") {
      if (saw_content_length_) {
        fail_fatal(ErrorCode::DuplicateRequiredHeader, offset,
                   "duplicate mandatory Content-Length header");
        return false;
      }
      saw_content_length_ = true;
    }

    header_name_ = std::move(name);
    header_value_ = std::move(value);
    header_field_offset_ = offset;
    header_active_ = true;
    return true;
  }

  bool finalize_current_header() {
    if (!header_active_) return true;

    Header header;
    header.name = std::move(header_name_);
    header.value = std::move(header_value_);
    header.offset = header_field_offset_;
    const std::string lower_name = to_lower_ascii(header.name);

    if (lower_name == "warc-type") {
      record_.type_name = header.value;
      record_.type = classify_record_type(header.value);
      record_.warc_type_header_offset = header.offset;
      if (header.value.empty()) {
        fail_fatal(ErrorCode::EmptyRequiredHeader, header.offset,
                   "mandatory WARC-Type is empty");
        return false;
      }
      if (!valid_field_name(header.value)) {
        fail_fatal(ErrorCode::MalformedHeader, header.offset,
                   "WARC-Type must be an RFC token");
        return false;
      }
    } else if (lower_name == "warc-record-id") {
      record_.record_id = header.value;
      record_.record_id_header_offset = header.offset;
      if (header.value.empty()) {
        fail_fatal(ErrorCode::EmptyRequiredHeader, header.offset,
                   "mandatory WARC-Record-ID is empty");
        return false;
      }
    } else if (lower_name == "warc-date") {
      record_.date = header.value;
      record_.date_header_offset = header.offset;
      if (!is_valid_warc_date(header.value)) {
        fail_fatal(ErrorCode::InvalidTimestamp, header.offset,
                   "WARC-Date is not a valid ISO 8601 UTC timestamp");
        return false;
      }
    } else if (lower_name == "content-length") {
      record_.content_length_header_offset = header.offset;
      std::uint64_t length = 0;
      const DecimalParse parse_result =
          parse_decimal_u64(header.value, length);
      if (parse_result == DecimalParse::Invalid) {
        fail_fatal(ErrorCode::InvalidContentLength, header.offset,
                   "Content-Length must contain only decimal digits");
        return false;
      }
      if (parse_result == DecimalParse::Overflow) {
        fail_fatal(ErrorCode::ContentLengthOverflow, header.offset,
                   "Content-Length exceeds 64-bit unsigned range");
        return false;
      }
      record_.content_length = length;
    } else if (lower_name == "warc-block-digest") {
      record_.block_digest = header.value;
      digest_.add_header(header.name, header.value, header.offset);
    } else if (lower_name == "warc-payload-digest") {
      record_.payload_digest = header.value;
      digest_.add_header(header.name, header.value, header.offset);
    } else if (lower_name == "warc-segment-origin-id") {
      record_.segment_origin_id = header.value;
    } else if (lower_name == "warc-segment-number") {
      std::uint64_t number = 0;
      if (parse_decimal_u64(header.value, number) == DecimalParse::Ok) {
        record_.segment_number = number;
      } else {
        add_record_error(ErrorCode::MalformedHeader, header.offset,
                         "WARC-Segment-Number is not a decimal integer");
      }
    } else if (lower_name == "warc-segment-length") {
      std::uint64_t length = 0;
      if (parse_decimal_u64(header.value, length) == DecimalParse::Ok) {
        record_.segment_length = length;
      } else {
        add_record_error(ErrorCode::MalformedHeader, header.offset,
                         "WARC-Segment-Length is not a decimal integer");
      }
    } else if (lower_name == "warc-warcinfo-id") {
      record_.warcinfo_id = header.value;
    } else if (lower_name == "warc-refers-to") {
      record_.refers_to = header.value;
    } else if (lower_name == "warc-target-uri") {
      record_.target_uri = header.value;
    } else if (lower_name == "warc-concurrent-to") {
      record_.concurrent_to.push_back(header.value);
    }

    record_.headers.push_back(std::move(header));
    header_active_ = false;
    header_name_.clear();
    header_value_.clear();
    return true;
  }

  void finish_headers(std::uint64_t header_end_offset,
                      std::uint64_t blank_line_offset) {
    if (!finalize_current_header()) return;

    if (!saw_type_) {
      fail_fatal(ErrorCode::MissingRequiredHeader, blank_line_offset,
                 "missing mandatory WARC-Type header");
      return;
    }
    if (!saw_record_id_) {
      fail_fatal(ErrorCode::MissingRequiredHeader, blank_line_offset,
                 "missing mandatory WARC-Record-ID header");
      return;
    }
    if (!saw_date_) {
      fail_fatal(ErrorCode::MissingRequiredHeader, blank_line_offset,
                 "missing mandatory WARC-Date header");
      return;
    }
    if (!saw_content_length_) {
      fail_fatal(ErrorCode::MissingRequiredHeader, blank_line_offset,
                 "missing mandatory Content-Length header");
      return;
    }

    const std::uint64_t maximum_length =
        std::numeric_limits<std::uint64_t>::max() - header_end_offset;
    if (record_.content_length > maximum_length) {
      fail_fatal(ErrorCode::ContentLengthOverflow,
                  record_.content_length_header_offset,
                  "Content-Length plus header offset exceeds 64-bit range",
                  header_end_offset);
      return;
    }

    record_.header_end_offset = header_end_offset;
    record_.payload_start_offset = header_end_offset;
    record_.payload_end_offset = header_end_offset + record_.content_length;
    payload_remaining_ = record_.content_length;
    payload_seen_ = 0;
    tail_matched_ = 0;
    state_ = (payload_remaining_ == 0) ? State::Tail : State::Payload;

    if (events_.headers) events_.headers(record_);
  }

  std::size_t handle_payload(ByteSpan data, std::size_t position) {
    const std::size_t available = data.size() - position;
    const std::uint64_t take64 =
        std::min(payload_remaining_, static_cast<std::uint64_t>(available));
    const std::size_t take = static_cast<std::size_t>(take64);
    const std::uint64_t chunk_offset =
        record_.payload_start_offset + payload_seen_;
    const ByteSpan chunk(data.data() + position, take);

    digest_.update(chunk);
    if (events_.payload) events_.payload(chunk_offset, chunk);

    payload_seen_ += take64;
    payload_remaining_ -= take64;
    position += take;

    if (payload_remaining_ == 0) {
      state_ = State::Tail;
      tail_matched_ = 0;
    }
    return position;
  }

  std::size_t handle_tail(ByteSpan data, std::uint64_t base,
                          std::size_t position) {
    static constexpr std::uint8_t kExpectedTail[4] = {'\r', '\n', '\r', '\n'};

    while (position < data.size() && tail_matched_ < 4) {
      const std::uint8_t byte = data[position];
      const std::uint64_t byte_offset = base + position;
      if (byte == kExpectedTail[tail_matched_]) {
        ++tail_matched_;
        ++position;
        continue;
      }

      ParseError error;
      error.code = ErrorCode::TailDelimiterMissing;
      error.offset = record_.payload_end_offset;
      error.detail_offset = byte_offset;
      error.message = "expected exactly CRLF CRLF after declared payload";
      report_error(error);
      enter_resync();
      return position;
    }

    if (tail_matched_ == 4) complete_record(base + position);
    return position;
  }

  std::size_t handle_resync(ByteSpan data, std::uint64_t base,
                            std::size_t position) {
    while (position < data.size()) {
      const std::uint8_t byte = data[position];
      const std::uint64_t offset = base + position;
      const std::optional<StartMatch> match =
          start_matcher_.feed(byte, offset);
      ++position;
      if (match.has_value()) {
        begin_record(match->version, match->start_offset, offset + 1);
        if (events_.recovered) events_.recovered(match->start_offset);
        return position;
      }
    }
    return position;
  }

  void complete_record(std::uint64_t end_offset) {
    record_.end_offset = end_offset;
    std::vector<ParseError> digest_errors =
        digest_.verify(record_.payload_end_offset);
    for (ParseError& error : digest_errors) {
      record_.errors.push_back(error);
      report_error(error);
    }
    record_.digest_ok = digest_errors.empty();

    ++completed_;
    if (events_.record_end) events_.record_end(record_);

    reset_record_state();
    state_ = State::Version;
    line_start_offset_ = end_offset;
    line_buffer_.clear();
    start_matcher_.reset();
  }
};

Parser::Parser(Events events, Options options)
    : impl_(std::make_unique<Impl>(std::move(events), std::move(options))) {}

Parser::~Parser() = default;
Parser::Parser(Parser&&) noexcept = default;
Parser& Parser::operator=(Parser&&) noexcept = default;

void Parser::feed(ByteSpan data) { impl_->feed(data); }

FinishResult Parser::finish() { return impl_->finish(); }

void Parser::reset() { impl_->reset(); }

std::uint64_t Parser::bytes_fed() const noexcept {
  return impl_->bytes_fed();
}

std::uint64_t Parser::records_completed() const noexcept {
  return impl_->records_completed();
}

std::uint64_t Parser::error_count() const noexcept {
  return impl_->error_count();
}

const Record& Parser::current_record() const noexcept {
  return impl_->current_record();
}

}  // namespace warc

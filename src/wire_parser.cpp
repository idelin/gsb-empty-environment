#include "audit_guard/audit_guard.h"

#include <string>

namespace audit_guard {

namespace {

uint32_t read_le32(const uint8_t* p) noexcept {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

bool is_valid_filter(uint32_t flags) noexcept {
  return flags == AUDIT_FILTER_USER || flags == AUDIT_FILTER_TASK ||
         flags == AUDIT_FILTER_EXIT || flags == AUDIT_FILTER_EXCLUDE ||
         flags == AUDIT_FILTER_FS;
}

bool is_string_field(uint32_t field) noexcept {
  switch (field) {
  case AUDIT_WATCH:
  case AUDIT_DIR:
  case AUDIT_EXE:
  case AUDIT_FILTERKEY:
  case AUDIT_SUBJ_USER:
  case AUDIT_SUBJ_ROLE:
  case AUDIT_SUBJ_TYPE:
  case AUDIT_SUBJ_SEN:
  case AUDIT_SUBJ_CLR:
  case AUDIT_OBJ_USER:
  case AUDIT_OBJ_ROLE:
  case AUDIT_OBJ_TYPE:
  case AUDIT_OBJ_LEV_LOW:
  case AUDIT_OBJ_LEV_HIGH:
    return true;
  default:
    return false;
  }
}

bool is_path_field(uint32_t field) noexcept {
  return field == AUDIT_WATCH || field == AUDIT_DIR || field == AUDIT_EXE;
}

bool is_known_numeric_field(uint32_t field) noexcept {
  switch (field) {
  case AUDIT_PID:
  case AUDIT_UID:
  case AUDIT_EUID:
  case AUDIT_SUID:
  case AUDIT_FSUID:
  case AUDIT_GID:
  case AUDIT_EGID:
  case AUDIT_SGID:
  case AUDIT_FSGID:
  case AUDIT_LOGINUID:
  case AUDIT_PERM:
  case AUDIT_ARCH:
  case AUDIT_MSGTYPE:
  case AUDIT_PPID:
  case AUDIT_EXIT:
  case AUDIT_SUCCESS:
  case AUDIT_PERSONALITY:
  case AUDIT_OBJ_UID:
  case AUDIT_OBJ_GID:
  case AUDIT_FIELD_COMPARE:
    return true;
  default:
    return false;
  }
}

bool contains_parent_component(const std::string& path) {
  std::size_t start = 0;
  while (start <= path.size()) {
    std::size_t slash = path.find('/', start);
    std::string component =
        path.substr(start, slash == std::string::npos ? std::string::npos
                                                      : slash - start);
    if (component == "..") {
      return true;
    }
    if (slash == std::string::npos) {
      break;
    }
    start = slash + 1;
  }
  return false;
}

} // namespace

bool Rule::has_syscall() const noexcept {
  for (uint32_t word : mask) {
    if (word != 0U) {
      return true;
    }
  }
  return false;
}

bool Rule::has_field(uint32_t field) const noexcept {
  return find_field(field) != nullptr;
}

const FieldCondition* Rule::find_field(uint32_t field) const noexcept {
  for (const FieldCondition& cond : fields) {
    if (cond.field == field) {
      return &cond;
    }
  }
  return nullptr;
}

std::vector<uint32_t> Rule::syscall_numbers() const {
  std::vector<uint32_t> numbers;
  for (uint32_t word = 0; word < AUDIT_SYSCALL_CLASSES; ++word) {
    uint32_t bits = mask[word];
    while (bits != 0U) {
      uint32_t bit = static_cast<uint32_t>(__builtin_ctz(bits));
      numbers.push_back(word * 32U + bit);
      bits &= bits - 1U;
    }
  }
  return numbers;
}

const char* to_string(ViolationCode code) noexcept {
  switch (code) {
  case ViolationCode::OK:
    return "OK";
  case ViolationCode::TRUNCATED_RECORD:
    return "TRUNCATED_RECORD";
  case ViolationCode::BUFFER_TOO_SHORT:
    return "BUFFER_TOO_SHORT";
  case ViolationCode::SIZE_MISMATCH:
    return "SIZE_MISMATCH";
  case ViolationCode::INVALID_FIELD_COUNT:
    return "INVALID_FIELD_COUNT";
  case ViolationCode::NONZERO_UNUSED_SLOT:
    return "NONZERO_UNUSED_SLOT";
  case ViolationCode::INVALID_FILTER:
    return "INVALID_FILTER";
  case ViolationCode::INVALID_ACTION:
    return "INVALID_ACTION";
  case ViolationCode::INVALID_FIELD:
    return "INVALID_FIELD";
  case ViolationCode::INVALID_OPERATOR:
    return "INVALID_OPERATOR";
  case ViolationCode::STRING_OVERRUN:
    return "STRING_OVERRUN";
  case ViolationCode::HIDDEN_TRAILING_BYTES:
    return "HIDDEN_TRAILING_BYTES";
  case ViolationCode::EMBEDDED_NUL:
    return "EMBEDDED_NUL";
  case ViolationCode::ZERO_LENGTH_STRING:
    return "ZERO_LENGTH_STRING";
  case ViolationCode::PATH_NOT_ABSOLUTE:
    return "PATH_NOT_ABSOLUTE";
  case ViolationCode::PATH_TRAVERSAL:
    return "PATH_TRAVERSAL";
  case ViolationCode::STRING_OPERATOR_MISMATCH:
    return "STRING_OPERATOR_MISMATCH";
  case ViolationCode::MISSING_ARCH_FILTER_BYPASS:
    return "MISSING_ARCH_FILTER_BYPASS";
  case ViolationCode::FIELD_NOT_ALLOWED_IN_FILTER:
    return "FIELD_NOT_ALLOWED_IN_FILTER";
  case ViolationCode::FIELD_DUPLICATE:
    return "FIELD_DUPLICATE";
  case ViolationCode::FIELD_CONFLICT:
    return "FIELD_CONFLICT";
  case ViolationCode::BITMAP_OUT_OF_RANGE:
    return "BITMAP_OUT_OF_RANGE";
  case ViolationCode::MANDATORY_EVENT_EXCLUDED:
    return "MANDATORY_EVENT_EXCLUDED";
  case ViolationCode::NEVER_RULE_SHADOWS_ALWAYS:
    return "NEVER_RULE_SHADOWS_ALWAYS";
  case ViolationCode::BASELINE_SYSCALL_UNCOVERED:
    return "BASELINE_SYSCALL_UNCOVERED";
  case ViolationCode::ROOT_EXEMPTION_FORBIDDEN:
    return "ROOT_EXEMPTION_FORBIDDEN";
  case ViolationCode::TRAILING_BYTES:
    return "TRAILING_BYTES";
  }
  return "UNKNOWN";
}

ValidationResult parse_rules(const uint8_t* data, std::size_t size) {
  ValidationResult result;
  std::size_t offset = 0;
  std::size_t rule_index = 0;

  auto add = [&](ViolationCode code, const std::string& detail) {
    result.violations.push_back(Violation{code, rule_index, detail});
  };

  while (offset < size) {
    if (size - offset < AUDIT_RULE_HEADER_SIZE) {
      add(ViolationCode::TRUNCATED_RECORD,
          "record header needs 1040 bytes, only " +
              std::to_string(size - offset) + " available");
      break;
    }

    const uint8_t* header = data + offset;
    const uint32_t flags = read_le32(header + 0);
    const uint32_t action = read_le32(header + 4);
    const uint32_t field_count = read_le32(header + 8);
    const uint32_t buflen = read_le32(header + 1036);

    const std::size_t record_size =
        AUDIT_RULE_HEADER_SIZE + static_cast<std::size_t>(buflen);
    if (record_size > size - offset) {
      add(ViolationCode::BUFFER_TOO_SHORT,
          "declared buflen " + std::to_string(buflen) +
              " exceeds remaining buffer");
      break;
    }

    Rule rule;
    rule.flags = flags;
    rule.action = action;
    rule.field_count = field_count;
    rule.record_offset = offset;
    rule.record_size = record_size;

    for (uint32_t i = 0; i < AUDIT_SYSCALL_CLASSES; ++i) {
      rule.mask[i] = read_le32(header + 12 + i * 4);
    }

    bool framing_bad = false;

    if (!is_valid_filter(flags)) {
      add(ViolationCode::INVALID_FILTER,
          "flags=" + std::to_string(flags) + " is not a legal filter list");
    }
    if (action != AUDIT_NEVER && action != AUDIT_ALWAYS) {
      add(ViolationCode::INVALID_ACTION,
          "action=" + std::to_string(action) +
              " is not NEVER(0)/ALWAYS(2)");
    }
    if (field_count > AUDIT_RULE_SLOTS) {
      add(ViolationCode::INVALID_FIELD_COUNT,
          "field_count=" + std::to_string(field_count) + " exceeds 64");
      framing_bad = true;
    }

    const uint32_t usable =
        field_count <= AUDIT_RULE_SLOTS ? field_count : AUDIT_RULE_SLOTS;

    if (field_count <= AUDIT_RULE_SLOTS) {
      for (uint32_t i = field_count; i < AUDIT_RULE_SLOTS; ++i) {
        uint32_t unused_field = read_le32(header + 268 + i * 4);
        uint32_t unused_value = read_le32(header + 524 + i * 4);
        uint32_t unused_flag = read_le32(header + 780 + i * 4);
        if (unused_field != 0U || unused_value != 0U ||
            unused_flag != 0U) {
          add(ViolationCode::NONZERO_UNUSED_SLOT,
              "unused slot " + std::to_string(i) + " is not zero");
          break;
        }
      }
    }

    const uint8_t* buf = header + AUDIT_RULE_HEADER_SIZE;
    std::size_t consumed = 0;

    for (uint32_t i = 0; i < usable; ++i) {
      uint32_t field_id = read_le32(header + 268 + i * 4);
      uint32_t value = read_le32(header + 524 + i * 4);
      uint32_t field_flag = read_le32(header + 780 + i * 4);

      FieldCondition cond;
      cond.field = field_id;
      cond.op = field_flag;
      cond.value = value;

      if (!is_string_field(field_id) &&
          !is_known_numeric_field(field_id)) {
        add(ViolationCode::INVALID_FIELD,
            "slot " + std::to_string(i) + " field=" +
                std::to_string(field_id) + " is unknown");
      }

      if (is_string_field(field_id)) {
        if (value == 0U) {
          add(ViolationCode::ZERO_LENGTH_STRING,
              "slot " + std::to_string(i) +
                  " string field has length 0");
        } else if (consumed + static_cast<std::size_t>(value) >
                   static_cast<std::size_t>(buflen)) {
          add(ViolationCode::STRING_OVERRUN,
              "string slice at slot " + std::to_string(i) + " consumes " +
                  std::to_string(value) + " bytes but only " +
                  std::to_string(static_cast<std::size_t>(buflen) -
                                 consumed) +
                  " remain in buf");
          framing_bad = true;
        } else {
          const uint8_t* slice = buf + consumed;
          std::size_t len = static_cast<std::size_t>(value);
          cond.text.assign(reinterpret_cast<const char*>(slice), len);
          cond.is_string = true;
          consumed += len;

          std::size_t scan_len = len;
          if (slice[len - 1] == 0U) {
            --scan_len;
          }
          for (std::size_t j = 0; j < scan_len; ++j) {
            if (slice[j] == 0U) {
              add(ViolationCode::EMBEDDED_NUL,
                  "slot " + std::to_string(i) +
                      " string contains embedded NUL at offset " +
                      std::to_string(j));
              break;
            }
          }

          if (is_path_field(field_id)) {
            std::string path = cond.text;
            if (!path.empty() && path.back() == '\0') {
              path.pop_back();
            }
            if (path.empty() || path.front() != '/') {
              add(ViolationCode::PATH_NOT_ABSOLUTE,
                  "slot " + std::to_string(i) + " path '" + path +
                      "' is not absolute");
            }
            if (contains_parent_component(path)) {
              add(ViolationCode::PATH_TRAVERSAL,
                  "slot " + std::to_string(i) + " path '" + path +
                      "' contains '..' traversal component");
            }
          }
        }
      }

      rule.fields.push_back(std::move(cond));
    }

    if (!framing_bad && consumed != static_cast<std::size_t>(buflen)) {
      add(ViolationCode::HIDDEN_TRAILING_BYTES,
          std::to_string(static_cast<std::size_t>(buflen) - consumed) +
              " unconsumed byte(s) hidden behind string slices");
    }

    result.rules.push_back(std::move(rule));
    offset += record_size;
    ++rule_index;
  }

  if (offset != size) {
    result.violations.push_back(
        Violation{ViolationCode::TRAILING_BYTES, rule_index,
                  std::to_string(size - offset) +
                      " trailing byte(s) after last record"});
  }

  return result;
}

} // namespace audit_guard

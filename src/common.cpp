#include "scep/common.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace scep {

Bytes operator+(const Bytes& lhs, const Bytes& rhs) {
  Bytes result;
  result.reserve(lhs.size() + rhs.size());
  result.insert(result.end(), lhs.begin(), lhs.end());
  result.insert(result.end(), rhs.begin(), rhs.end());
  return result;
}

Bytes concatBytes(std::initializer_list<ByteView> parts) {
  std::size_t total = 0;
  for (const ByteView& part : parts) total += part.size();
  Bytes result;
  result.reserve(total);
  for (const ByteView& part : parts) {
    result.insert(result.end(), part.data(), part.data() + part.size());
  }
  return result;
}

namespace {

char hexNibble(std::uint8_t value, bool lower) {
  if (value < 10) return static_cast<char>('0' + value);
  return static_cast<char>((lower ? 'a' : 'A') + (value - 10));
}

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Days from civil date (Howard Hinnant's days_from_civil algorithm).
std::int64_t daysFromCivil(int year, int month, int day) {
  std::int64_t y = year;
  y -= month <= 2 ? 1 : 0;
  const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy =
      static_cast<unsigned>((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 +
                            day - 1);
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

void appendUtf8(std::string& out, std::uint32_t codepoint) {
  if (codepoint < 0x80) {
    out.push_back(static_cast<char>(codepoint));
  } else if (codepoint < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else if (codepoint < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
  }
}

}  // namespace

std::string toHex(ByteView data, bool lower) {
  std::string result;
  result.resize(data.size() * 2);
  for (std::size_t i = 0; i < data.size(); ++i) {
    result[2 * i] = hexNibble(data[i] >> 4, lower);
    result[2 * i + 1] = hexNibble(data[i] & 0x0F, lower);
  }
  return result;
}

Bytes fromHex(const std::string& hex) {
  if (hex.size() % 2 != 0) return {};
  Bytes result;
  result.reserve(hex.size() / 2);
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    int high = hexValue(hex[i]);
    int low = hexValue(hex[i + 1]);
    if (high < 0 || low < 0) return {};
    result.push_back(static_cast<std::uint8_t>((high << 4) | low));
  }
  return result;
}

bool hexEqualsIgnoreCase(const std::string& asciiHex, ByteView expectedDigest) {
  if (asciiHex.size() != expectedDigest.size() * 2) return false;
  std::string expected = toHex(expectedDigest, true);
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < expected.size(); ++i) {
    char a = asciiHex[i];
    if (a >= 'A' && a <= 'F') a = static_cast<char>(a + ('a' - 'A'));
    diff |= static_cast<std::uint8_t>(static_cast<unsigned char>(a) ^
                                      static_cast<unsigned char>(expected[i]));
  }
  return diff == 0;
}

bool constantTimeEqual(ByteView a, ByteView b) {
  if (a.size() != b.size()) return false;
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) diff |= a[i] ^ b[i];
  return diff == 0;
}

bool isPrintableAscii(ByteView data) {
  for (std::uint8_t c : data) {
    if (c < 0x20 || c > 0x7E) return false;
  }
  return true;
}

std::string bytesToUtf8ForComparison(std::uint8_t stringTag,
                                    ByteView content) {
  std::string out;
  out.reserve(content.size());
  switch (stringTag) {
    case 0x0C:  // UTF8String
      out.assign(reinterpret_cast<const char*>(content.data()),
                 content.size());
      return out;
    case 0x13:  // PrintableString (ASCII subset)
    case 0x16:  // IA5String (ASCII)
    case 0x1A:  // VisibleString
      out.assign(reinterpret_cast<const char*>(content.data()),
                 content.size());
      return out;
    case 0x14: {  // T61String / Teletex (ISO-8859-1-ish)
      for (std::uint8_t c : content) appendUtf8(out, c);
      return out;
    }
    case 0x1E: {  // BMPString (UCS-2 big endian)
      for (std::size_t i = 0; i + 1 < content.size(); i += 2) {
        std::uint32_t cp = (static_cast<std::uint32_t>(content[i]) << 8) |
                           content[i + 1];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 3 < content.size()) {
          std::uint32_t low =
              (static_cast<std::uint32_t>(content[i + 2]) << 8) |
              content[i + 3];
          if (low >= 0xDC00 && low <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            i += 2;
          }
        }
        appendUtf8(out, cp);
      }
      return out;
    }
    case 0x1C: {  // UniversalString (UCS-4 big endian)
      for (std::size_t i = 0; i + 3 < content.size(); i += 4) {
        std::uint32_t cp =
            (static_cast<std::uint32_t>(content[i]) << 24) |
            (static_cast<std::uint32_t>(content[i + 1]) << 16) |
            (static_cast<std::uint32_t>(content[i + 2]) << 8) |
            content[i + 3];
        appendUtf8(out, cp);
      }
      return out;
    }
    default:
      // Unknown string encoding: keep raw bytes so comparisons stay exact.
      out.assign(reinterpret_cast<const char*>(content.data()),
                 content.size());
      return out;
  }
}

std::int64_t civilToSeconds(int year, int month, int day, int hour,
                            int minute, int second) {
  return daysFromCivil(year, month, day) * 86400 + hour * 3600 +
         minute * 60 + second;
}

const char* errorCodeName(ErrorCode code) {
  switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::MalformedDer: return "MalformedDer";
    case ErrorCode::UnsupportedMessageType: return "UnsupportedMessageType";
    case ErrorCode::MissingAttribute: return "MissingAttribute";
    case ErrorCode::MissingPayload: return "MissingPayload";
    case ErrorCode::DuplicateAttribute: return "DuplicateAttribute";
    case ErrorCode::AttributeTagMismatch: return "AttributeTagMismatch";
    case ErrorCode::InvalidNonceLength: return "InvalidNonceLength";
    case ErrorCode::RecipientNoncePresent: return "RecipientNoncePresent";
    case ErrorCode::NonceReplay: return "NonceReplay";
    case ErrorCode::NonceEchoMismatch: return "NonceEchoMismatch";
    case ErrorCode::WeakAlgorithm: return "WeakAlgorithm";
    case ErrorCode::CryptoCallbackMissing: return "CryptoCallbackMissing";
    case ErrorCode::CsrParseError: return "CsrParseError";
    case ErrorCode::CsrSignatureInvalid: return "CsrSignatureInvalid";
    case ErrorCode::TransactionIdMismatch: return "TransactionIdMismatch";
    case ErrorCode::CmsDigestMismatch: return "CmsDigestMismatch";
    case ErrorCode::MessageSignatureInvalid: return "MessageSignatureInvalid";
    case ErrorCode::UnknownSigner: return "UnknownSigner";
    case ErrorCode::ChallengeMissing: return "ChallengeMissing";
    case ErrorCode::ChallengeMismatch: return "ChallengeMismatch";
    case ErrorCode::ChallengeConsumed: return "ChallengeConsumed";
    case ErrorCode::UnknownTransaction: return "UnknownTransaction";
    case ErrorCode::TransactionExpired: return "TransactionExpired";
    case ErrorCode::TransactionKeyMismatch: return "TransactionKeyMismatch";
    case ErrorCode::TransactionNotPending: return "TransactionNotPending";
    case ErrorCode::CertChainInvalid: return "CertChainInvalid";
    case ErrorCode::CertNotYetValid: return "CertNotYetValid";
    case ErrorCode::CertExpired: return "CertExpired";
    case ErrorCode::CertRevoked: return "CertRevoked";
    case ErrorCode::RenewalWindowClosed: return "RenewalWindowClosed";
    case ErrorCode::IdentityMismatch: return "IdentityMismatch";
    case ErrorCode::InternalError: return "InternalError";
  }
  return "UnknownErrorCode";
}

}  // namespace scep

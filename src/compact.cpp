#include "beam_detail.hpp"

#include <array>
#include <cstdio>
#include <sstream>

namespace beam_audit {
namespace {

std::uint64_t read_big_endian_bytes(ByteReader& reader, std::size_t count) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < count; ++i) {
    value = (value << 8) | static_cast<std::uint64_t>(reader.read_u8());
  }
  return value;
}

}  // namespace

CompactTerm read_compact_term(ByteReader& reader, std::size_t max_chain,
                             unsigned depth) {
  if (depth > max_chain) {
    throw BeamFormatError("compact term nesting/chain limit exceeded",
                          reader.position());
  }

  const std::size_t start = reader.position();
  const std::uint8_t first = reader.read_u8();
  CompactTerm term;
  term.tag = static_cast<TermTag>(first & 0x07U);

  if ((first & 0x08U) == 0) {
    term.value = static_cast<std::uint64_t>(first >> 4);
  } else if ((first & 0x10U) == 0) {
    const std::uint8_t low = reader.read_u8();
    term.value = (static_cast<std::uint64_t>(first & 0xE0U) << 3) |
                 static_cast<std::uint64_t>(low);
  } else if ((first >> 5) != 0x07U) {
    const std::size_t byte_count =
        static_cast<std::size_t>(first >> 5) + 2U;
    if (byte_count > 8U) {
      throw BeamFormatError("compact integer width exceeds 64 bits", start);
    }
    term.value = read_big_endian_bytes(reader, byte_count);
  } else {
    const std::uint8_t length_byte = reader.read_u8();
    if (length_byte > 8U) {
      throw BeamFormatError("compact bignum width exceeds audit limit",
                            start);
    }
    term.value = read_big_endian_bytes(reader, length_byte);
  }

  term.encoded_size = reader.position() - start;
  if (term.tag == TermTag::Integer && term.value <=
                                         static_cast<std::uint64_t>(
                                             INT64_MAX)) {
    term.has_signed_value = true;
    term.signed_value = static_cast<std::int64_t>(term.value);
  }

  // Extended tags are used for structured operands.  The common scalar
  // integer/length forms above are already consumed; tag 7 also carries an
  // extended kind in the upper nibble.  Structured lists encountered by the
  // instruction table are recursively decoded by the code decoder through
  // operand-shape aware helpers.
  if (term.tag == TermTag::Extended) {
    term.extended_kind = static_cast<std::uint8_t>(first >> 4);
  }

  return term;
}

std::string CompactTerm::tag_name() const {
  switch (tag) {
    case TermTag::Literal:
      return "u";
    case TermTag::Integer:
      return "i";
    case TermTag::Atom:
      return "a";
    case TermTag::XRegister:
      return "x";
    case TermTag::YRegister:
      return "y";
    case TermTag::Label:
      return "f";
    case TermTag::Character:
      return "h";
    case TermTag::Extended:
      return "z";
  }
  return "?";
}

std::string CompactTerm::to_string() const {
  std::ostringstream out;
  out << tag_name() << '(' << value;
  if (!children.empty()) {
    out << '[';
    for (std::size_t i = 0; i < children.size(); ++i) {
      if (i != 0) {
        out << ',';
      }
      out << children[i].to_string();
    }
    out << ']';
  }
  out << ')';
  return out.str();
}

}  // namespace beam_audit

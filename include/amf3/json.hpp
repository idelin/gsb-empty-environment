#pragma once

#include "amf3/audit.hpp"

#include <cstdint>
#include <ostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace amf3 {

inline std::string base64_encode(std::span<const std::uint8_t> data) {
  static const char alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string result;
  result.reserve(((data.size() + 2) / 3) * 4);
  std::size_t i = 0;
  while (i + 3 <= data.size()) {
    const std::uint32_t triple =
        (static_cast<std::uint32_t>(data[i]) << 16) |
        (static_cast<std::uint32_t>(data[i + 1]) << 8) |
        static_cast<std::uint32_t>(data[i + 2]);
    result.push_back(alphabet[(triple >> 18) & 63]);
    result.push_back(alphabet[(triple >> 12) & 63]);
    result.push_back(alphabet[(triple >> 6) & 63]);
    result.push_back(alphabet[triple & 63]);
    i += 3;
  }
  const std::size_t remaining = data.size() - i;
  if (remaining == 1) {
    const std::uint32_t triple = static_cast<std::uint32_t>(data[i]) << 16;
    result.push_back(alphabet[(triple >> 18) & 63]);
    result.push_back(alphabet[(triple >> 12) & 63]);
    result.push_back('=');
    result.push_back('=');
  } else if (remaining == 2) {
    const std::uint32_t triple =
        (static_cast<std::uint32_t>(data[i]) << 16) |
        (static_cast<std::uint32_t>(data[i + 1]) << 8);
    result.push_back(alphabet[(triple >> 18) & 63]);
    result.push_back(alphabet[(triple >> 12) & 63]);
    result.push_back(alphabet[(triple >> 6) & 63]);
    result.push_back('=');
  }
  return result;
}

namespace detail {

class JsonValueWriter {
public:
  explicit JsonValueWriter(std::ostream& out) : out_(out) {}

  void write(const Value& value) {
    if (!value.valid()) {
      out_ << "null";
      return;
    }
    const Node* node = value.node().get();
    auto found = ids_.find(node);
    if (found != ids_.end()) {
      out_ << "{\"$ref\":" << found->second << '}';
      return;
    }
    const std::uint64_t id = next_id_++;
    ids_.emplace(node, id);

    out_ << "{\"type\":\"" << type_name(value.type()) << "\",\"id\":" << id;
    switch (value.type()) {
      case ValueType::Undefined:
      case ValueType::Null:
        break;
      case ValueType::Bool:
        out_ << ",\"value\":" << (value.as_bool() ? "true" : "false");
        break;
      case ValueType::Integer:
        out_ << ",\"i29\":" << value.as_integer().signed_value
             << ",\"u29\":" << value.as_integer().u29;
        break;
      case ValueType::Double:
        out_ << ",\"value\":" << number(value.as_double());
        break;
      case ValueType::Date:
        out_ << ",\"epoch_millis\":" << number(value.as_date_millis());
        break;
      case ValueType::String:
        out_ << ",\"value\":" << quote_utf8(value.as_string());
        break;
      case ValueType::Xml:
      case ValueType::XmlDocument:
        out_ << ",\"value\":" << quote_utf8(value.as_string());
        break;
      case ValueType::ByteArray: {
        const auto& bytes = value.as_byte_array().bytes;
        out_ << ",\"length\":" << bytes.size();
        if (bytes.size() <= 4096) {
          out_ << ",\"base64\":\""
               << base64_encode(std::span<const std::uint8_t>(bytes.data(), bytes.size()))
               << '"';
        }
        break;
      }
      case ValueType::Array: {
        const ArrayData& array = value.as_array();
        out_ << ",\"dense_count\":" << array.dense_count_declared;
        out_ << ",\"sparse\":[";
        for (std::size_t i = 0; i < array.sparse.size(); ++i) {
          if (i) out_ << ',';
          out_ << "{\"key\":" << quote_utf8(array.sparse[i].key) << ",\"value\":";
          write(array.sparse[i].value);
          out_ << '}';
        }
        out_ << "],\"dense\":[";
        for (std::size_t i = 0; i < array.dense.size(); ++i) {
          if (i) out_ << ',';
          write(array.dense[i]);
        }
        out_ << ']';
        break;
      }
      case ValueType::Object: {
        const ObjectData& object = value.as_object();
        out_ << ",\"class\":" << quote_utf8(object.class_name)
             << ",\"dynamic\":" << (object.dynamic ? "true" : "false")
             << ",\"externalizable\":" << (object.externalizable ? "true" : "false")
             << ",\"trait_index\":" << object.trait_index
             << ",\"sealed_names\":[";
        for (std::size_t i = 0; i < object.sealed_names.size(); ++i) {
          if (i) out_ << ',';
          out_ << quote_utf8(object.sealed_names[i]);
        }
        out_ << "],\"sealed_values\":[";
        for (std::size_t i = 0; i < object.sealed_values.size(); ++i) {
          if (i) out_ << ',';
          write(object.sealed_values[i]);
        }
        out_ << "],\"dynamic_properties\":[";
        for (std::size_t i = 0; i < object.dynamic_properties.size(); ++i) {
          if (i) out_ << ',';
          out_ << "{\"key\":" << quote_utf8(object.dynamic_properties[i].first)
               << ",\"value\":";
          write(object.dynamic_properties[i].second);
          out_ << '}';
        }
        out_ << ']';
        break;
      }
      case ValueType::Vector: {
        const VectorData& vector = value.as_vector();
        const char* element_type = "object";
        if (vector.marker == Marker::VectorInt) element_type = "int";
        else if (vector.marker == Marker::VectorUInt) element_type = "uint";
        else if (vector.marker == Marker::VectorDouble) element_type = "double";
        out_ << ",\"element_type\":\"" << element_type << "\""
             << ",\"count\":" << vector.int_values.size() + vector.uint_values.size() +
                                    vector.double_values.size() +
                                    vector.object_values.size()
             << ",\"fixed\":" << (vector.fixed ? "true" : "false")
             << ",\"type_name\":" << quote_utf8(vector.type_name);
        out_ << ",\"values\":[";
        bool first = true;
        if (vector.marker == Marker::VectorInt) {
          for (std::int32_t v : vector.int_values) {
            if (!first) out_ << ',';
            first = false;
            out_ << v;
          }
        } else if (vector.marker == Marker::VectorUInt) {
          for (std::uint32_t v : vector.uint_values) {
            if (!first) out_ << ',';
            first = false;
            out_ << v;
          }
        } else if (vector.marker == Marker::VectorDouble) {
          for (double v : vector.double_values) {
            if (!first) out_ << ',';
            first = false;
            out_ << number(v);
          }
        } else {
          for (const Value& v : vector.object_values) {
            if (!first) out_ << ',';
            first = false;
            write(v);
          }
        }
        out_ << ']';
        break;
      }
      case ValueType::Dictionary: {
        const DictionaryData& dictionary = value.as_dictionary();
        out_ << ",\"weak_keys\":" << (dictionary.weak_keys ? "true" : "false")
             << ",\"entries\":[";
        for (std::size_t i = 0; i < dictionary.entries.size(); ++i) {
          if (i) out_ << ',';
          out_ << "{\"key\":";
          write(dictionary.entries[i].key);
          out_ << ",\"value\":";
          write(dictionary.entries[i].value);
          out_ << '}';
        }
        out_ << ']';
        break;
      }
    }
    out_ << '}';
  }

  static const char* type_name(ValueType type) {
    switch (type) {
      case ValueType::Undefined: return "undefined";
      case ValueType::Null: return "null";
      case ValueType::Bool: return "bool";
      case ValueType::Integer: return "integer";
      case ValueType::Double: return "double";
      case ValueType::String: return "string";
      case ValueType::Date: return "date";
      case ValueType::ByteArray: return "byte_array";
      case ValueType::Array: return "array";
      case ValueType::Object: return "object";
      case ValueType::Vector: return "vector";
      case ValueType::Dictionary: return "dictionary";
      case ValueType::Xml: return "xml";
      case ValueType::XmlDocument: return "xml_document";
    }
    return "unknown";
  }

  static std::string number(double value) {
    if (std::isnan(value)) return "null";
    if (std::isinf(value)) return value < 0 ? "-1e999" : "1e999";
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
  }

private:
  std::ostream& out_;
  std::unordered_map<const Node*, std::uint64_t> ids_;
  std::uint64_t next_id_ = 0;
};

inline void write_diagnostic_json(std::ostream& out, const Diagnostic& d,
                                 const std::string& indent = "    ") {
  out << indent << '{'
      << "\"code\":\"" << error_code_name(d.code) << "\","
      << "\"offset\":" << d.offset << ','
      << "\"table\":\"";
  switch (d.table) {
    case TableId::String: out << "string"; break;
    case TableId::Object: out << "object"; break;
    case TableId::Traits: out << "traits"; break;
  }
  out << "\",\"index\":" << d.index << ','
      << "\"marker\":" << static_cast<unsigned>(d.marker) << ','
      << "\"class\":" << quote_utf8(d.class_name) << ','
      << "\"message\":" << quote_utf8(d.message) << '}';
}

}  // namespace detail

/// Render a complete DecodeResult as a single JSON document.
inline std::string render_json(const DecodeResult& result) {
  std::ostringstream out;
  out << "{\n  \"format\":\"amf3-decode-result\",\n"
      << "  \"library\":\"amf3-stream\",\n"
      << "  \"version\":\"" << kVersionString << "\",\n"
      << "  \"ok\":" << (result.ok() ? "true" : "false") << ",\n"
      << "  \"bytes_consumed\":" << result.bytes_consumed << ",\n"
      << "  \"messages\":[\n";
  detail::JsonValueWriter writer(out);
  for (std::size_t i = 0; i < result.messages.size(); ++i) {
    const Message& message = result.messages[i];
    out << "    {\"index\":" << message.index
        << ",\"start_offset\":" << message.start_offset
        << ",\"end_offset\":" << message.end_offset
        << ",\"root\":";
    writer.write(message.root);
    out << '}';
    if (i + 1 < result.messages.size()) out << ',';
    out << '\n';
  }
  out << "  ],\n  \"diagnostics\":[";
  for (std::size_t i = 0; i < result.diagnostics.size(); ++i) {
    out << (i == 0 ? "\n" : ",\n");
    detail::write_diagnostic_json(out, result.diagnostics[i]);
  }
  if (!result.diagnostics.empty()) out << "\n  ";
  out << "],\n  \"recoveries\":[";
  for (std::size_t i = 0; i < result.recoveries.size(); ++i) {
    const RecoveryRecord& recovery = result.recoveries[i];
    out << (i == 0 ? "\n    " : ",\n    ");
    out << "{\"scan_start\":" << recovery.scan_start
        << ",\"resume_offset\":" << recovery.resume_offset
        << ",\"skipped_bytes\":" << recovery.skipped_bytes
        << ",\"error\":";
    detail::write_diagnostic_json(out, recovery.error, "      ");
    out << '}';
  }
  if (!result.recoveries.empty()) out << "\n  ";
  out << "]\n}\n";
  return out.str();
}

/// Render a DecodeResult (e.g. from the resilient path) as indented trace text.
inline void render_trace_result(std::ostream& out, const DecodeResult& result) {
  struct TraceWalker {
    std::ostream& out;
    std::unordered_map<const Node*, std::uint64_t> ids;
    std::uint64_t next_id = 0;

    std::uint64_t id_for(const Node* node) {
      auto it = ids.find(node);
      if (it != ids.end()) return it->second;
      const std::uint64_t id = next_id++;
      ids.emplace(node, id);
      return id;
    }

    void walk(const Value& value, int depth, const std::string& label = {}) {
      const std::string pad(static_cast<std::size_t>(depth) * 2, ' ');
      if (!value.valid()) {
        out << pad << label << "NULL-HANDLE\n";
        return;
      }
      const Node* node = value.node().get();
      auto existing = ids.find(node);
      if (existing != ids.end()) {
        out << pad << label << "<reference to node #" << existing->second << ">\n";
        return;
      }
      const std::uint64_t id = id_for(node);
      out << pad << label << '[' << id << "] " << detail::JsonValueWriter::type_name(value.type())
          << " @0x" << std::hex << value.offset() << std::dec << '\n';
      switch (value.type()) {
        case ValueType::Bool:
          out << pad << "  value=" << (value.as_bool() ? "true" : "false") << '\n';
          break;
        case ValueType::Integer:
          out << pad << "  i29=" << value.as_integer().signed_value
              << " u29=" << value.as_integer().u29 << '\n';
          break;
        case ValueType::Double:
        case ValueType::Date:
          out << pad << "  value=" << value.as_double() << '\n';
          break;
        case ValueType::String:
        case ValueType::Xml:
        case ValueType::XmlDocument:
          out << pad << "  text=" << quote_utf8(value.as_string()) << '\n';
          break;
        case ValueType::ByteArray:
          out << pad << "  length=" << value.as_byte_array().bytes.size() << '\n';
          break;
        case ValueType::Array: {
          const ArrayData& a = value.as_array();
          for (const auto& entry : a.sparse) {
            out << pad << "  KEY " << quote_utf8(entry.key) << '\n';
            walk(entry.value, depth + 2);
          }
          for (const auto& child : a.dense) walk(child, depth + 1, "DENSE ");
          break;
        }
        case ValueType::Object: {
          const ObjectData& o = value.as_object();
          out << pad << "  class=" << quote_utf8(o.class_name)
              << " dynamic=" << o.dynamic << " externalizable=" << o.externalizable
              << " trait#" << o.trait_index << '\n';
          for (std::size_t i = 0; i < o.sealed_names.size(); ++i) {
            out << pad << "  SEALED[" << i << "] " << quote_utf8(o.sealed_names[i])
                << '\n';
          }
          for (const auto& child : o.sealed_values) walk(child, depth + 1, "SEALED-VALUE ");
          for (const auto& prop : o.dynamic_properties) {
            out << pad << "  DYNAMIC " << quote_utf8(prop.first) << '\n';
            walk(prop.second, depth + 2);
          }
          break;
        }
        case ValueType::Vector: {
          const VectorData& v = value.as_vector();
          out << pad << "  marker=0x" << std::hex << static_cast<unsigned>(v.marker)
              << std::dec << " count="
              << v.int_values.size() + v.uint_values.size() + v.double_values.size() +
                     v.object_values.size()
              << " fixed=" << v.fixed << " type=" << quote_utf8(v.type_name) << '\n';
          for (std::int32_t x : v.int_values) out << pad << "  int " << x << '\n';
          for (std::uint32_t x : v.uint_values) out << pad << "  uint " << x << '\n';
          for (double x : v.double_values) out << pad << "  double " << x << '\n';
          for (const auto& child : v.object_values) walk(child, depth + 1);
          break;
        }
        case ValueType::Dictionary: {
          const DictionaryData& d = value.as_dictionary();
          out << pad << "  weak_keys=" << d.weak_keys << '\n';
          for (const auto& entry : d.entries) {
            out << pad << "  ENTRY KEY:\n";
            walk(entry.key, depth + 2);
            out << pad << "  ENTRY VALUE:\n";
            walk(entry.value, depth + 2);
          }
          break;
        }
        default:
          break;
      }
    }
  };

  for (const Message& message : result.messages) {
    out << "MESSAGE #" << message.index << " start=0x" << std::hex
        << message.start_offset << " end=0x" << message.end_offset << std::dec << '\n';
    TraceWalker walker{out, {}};
    walker.walk(message.root, 1);
  }
  for (const Diagnostic& diagnostic : result.diagnostics) {
    out << "DIAGNOSTIC " << diagnostic.format() << '\n';
  }
  for (const RecoveryRecord& recovery : result.recoveries) {
    out << "RECOVERY error_offset=" << recovery.error.offset
        << " resume_offset=" << recovery.resume_offset
        << " skipped=" << recovery.skipped_bytes << '\n';
  }
}

}  // namespace amf3

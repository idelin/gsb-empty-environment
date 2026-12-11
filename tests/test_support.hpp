#pragma once

#include "step21/parser.hpp"

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

namespace test_support {

inline std::string_view value_kind_name(step21::ValueKind kind) {
    switch (kind) {
    case step21::ValueKind::Null:
        return "null";
    case step21::ValueKind::Derived:
        return "derived";
    case step21::ValueKind::Integer:
        return "integer";
    case step21::ValueKind::Real:
        return "real";
    case step21::ValueKind::String:
        return "string";
    case step21::ValueKind::Binary:
        return "binary";
    case step21::ValueKind::Enumeration:
        return "enum";
    case step21::ValueKind::Reference:
        return "ref";
    case step21::ValueKind::Typed:
        return "typed";
    case step21::ValueKind::List:
        return "list";
    }
    return "?";
}

inline void append_escaped(std::ostringstream& out, std::string_view value) {
    for (const unsigned char c : value) {
        if (c >= 0x20u && c < 0x7Fu && c != '\\') {
            out << static_cast<char>(c);
        } else {
            constexpr char digits[] = "0123456789ABCDEF";
            out << "\\x" << digits[(c >> 4u) & 0x0Fu] << digits[c & 0x0Fu];
        }
    }
}

inline void append_value(std::ostringstream& out, const step21::Value& value) {
    out << value_kind_name(value.kind) << '(';
    append_escaped(out, value.text);
    out << ',';
    if (value.kind == step21::ValueKind::Reference) {
        out << value.reference;
    }
    if (value.kind == step21::ValueKind::Binary) {
        out << static_cast<unsigned int>(value.binary.unused_bits) << ':';
        for (const auto byte : value.binary.bytes) {
            constexpr char digits[] = "0123456789ABCDEF";
            out << digits[(byte >> 4u) & 0x0Fu] << digits[byte & 0x0Fu];
        }
    }
    if (!value.values.empty()) {
        out << '[';
        for (const auto& child : value.values) {
            append_value(out, child);
            out << ';';
        }
        out << ']';
    }
    out << ')';
}

inline std::string trace(std::string_view input, const step21::Options& options = {},
                         const std::vector<std::size_t>& cuts = {}) {
    struct Sink final : step21::EventSink {
        std::ostringstream out;

        void on_document_begin(const step21::DocumentInfo& info) override {
            out << "DB:" << info.index << '@' << info.location.byte << '\n';
        }

        void on_section_begin(const step21::SectionInfo& info) override {
            out << "SB:" << static_cast<int>(info.kind) << '@' << info.location.byte << '(';
            for (const auto& parameter : info.parameters) {
                append_value(out, parameter);
                out << ';';
            }
            out << ")\n";
        }

        void on_entity(step21::Entity&& entity) override {
            out << "E:" << entity.has_id << ':' << entity.id << ':' << entity.name << ':';
            if (entity.is_complex) {
                for (const auto& part : entity.parts) {
                    out << part.name << '(';
                    for (const auto& parameter : part.parameters) {
                        append_value(out, parameter);
                        out << ';';
                    }
                    out << ')';
                }
            } else {
                for (const auto& parameter : entity.parameters) {
                    append_value(out, parameter);
                    out << ';';
                }
            }
            out << '@' << entity.location.byte << '\n';
        }

        void on_anchor(const step21::LinkEntry& entry) override {
            out << "A:" << entry.name << ':' << static_cast<int>(entry.target_kind) << ':'
                << entry.target_id << ':' << entry.resource << '\n';
        }

        void on_reference(const step21::LinkEntry& entry) override {
            out << "R:" << entry.name << ':' << static_cast<int>(entry.target_kind) << ':'
                << entry.target_id << ':' << entry.resource << '\n';
        }

        void on_section_end(const step21::SectionInfo& info) override {
            out << "SE:" << static_cast<int>(info.kind) << ':' << info.entity_count << '\n';
        }

        void on_document_end(const step21::DocumentInfo& info) override {
            out << "DE:" << info.index << ':' << info.section_count << '\n';
        }

        void on_diagnostic(const step21::Diagnostic& diagnostic) override {
            out << "X:" << static_cast<int>(diagnostic.code) << '@' << diagnostic.location.byte << ':'
                << diagnostic.location.line << ':' << diagnostic.location.column << ':'
                << diagnostic.recovered << ':' << diagnostic.message << '\n';
        }
    };

    Sink sink;
    step21::Parser parser(sink, options);
    std::size_t begin = 0;
    for (const std::size_t cut : cuts) {
        const std::size_t end = std::min(cut, input.size());
        parser.feed(input.substr(begin, end - begin));
        begin = end;
    }
    parser.feed(input.substr(begin));
    parser.finish();
    sink.out << "ST:" << parser.statistics().bytes_received << ':'
             << parser.statistics().documents << ':' << parser.statistics().sections << ':'
             << parser.statistics().entities << ':' << parser.statistics().anchors << ':'
             << parser.statistics().references << ':' << parser.statistics().diagnostics << ':'
             << parser.empty_stream() << '\n';
    return sink.out.str();
}

} // namespace test_support

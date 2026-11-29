#pragma once

#include "nftguard/nftguard.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nftguard::detail {

struct Attr {
    std::uint16_t type = 0;
    std::uint16_t raw_type = 0;
    std::size_t offset = 0;
    ByteView payload;
};

using Attrs = std::vector<Attr>;

struct Context {
    std::vector<Diagnostic>* diagnostics = nullptr;
    std::string table;
    std::string chain;
    std::optional<std::size_t> rule;
    std::optional<std::size_t> expression;
    std::size_t offset = 0;
};

void report(Context& context, DiagnosticCode code, std::string message);
void report_at(Context& context, DiagnosticCode code, std::string message,
               std::size_t offset);

bool parse_attrs(ByteView parent, std::size_t parent_offset, Attrs& result,
                 Context& context);

const Attr* required_attr(const Attrs& attributes, std::uint16_t type,
                          std::string_view name, Context& context);
const Attr* optional_attr(const Attrs& attributes, std::uint16_t type,
                          std::string_view name, Context& context);

bool read_u32(const Attr& attr, std::string_view name, Context& context,
              std::uint32_t& value);
bool read_u64(const Attr& attr, std::string_view name, Context& context,
              std::uint64_t& value);
bool read_string(const Attr& attr, std::string_view name, Context& context,
                 std::string& value);
bool read_nested(const Attr& attr, std::string_view name, Context& context,
                 Attrs& children);

}  // namespace nftguard::detail

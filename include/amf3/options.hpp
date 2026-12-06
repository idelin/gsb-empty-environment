#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "amf3/dialect.hpp"
#include "amf3/error.hpp"
#include "amf3/value.hpp"

namespace amf3 {

// Context handed to a trusted Externalizable decoder.  The AMF3 layer has
// already parsed the traits header (class name, sealed member names and flags)
// but treats the externalized body as opaque.
struct ExternalizableContext {
    std::string className;
    std::vector<std::string> traitNames;
    bool dynamic = false;
};

// Safe, bounded cursor exposed to registered externalizable decoders.  All
// reads are bounds-checked against the original message and share the parser's
// depth/node accounting when readAmf3Value() is used.
class ExternalizableReader {
public:
    virtual ~ExternalizableReader() = default;

    virtual std::uint8_t readU8() = 0;
    virtual std::uint32_t readU29() = 0;
    virtual std::string readRawBytes(std::size_t count) = 0;
    virtual std::size_t remaining() const = 0;

    // Decode one nested AMF3 value with the same security policy.
    virtual std::shared_ptr<Value> readAmf3Value() = 0;
};

// Trusted application-provided decoder for objects carrying the
// externalizable trait flag.  The library rejects such objects by default;
// registering a handler is the explicit opt-in for a trusted codec.  The
// handler must return the decoded object (never nullptr).
using ExternalizableHandler =
    std::function<std::shared_ptr<Value>(ExternalizableReader& reader,
                                        const ExternalizableContext& context)>;

// Security and compatibility knobs for one decode call.  Defaults are chosen
// for untrusted network input: small recursion and allocation budgets that
// still admit genuinely complex messages.
struct ParseOptions {
    Dialect dialect = Dialect::Streaming;

    // Maximum nesting depth of AMF3 values (recursion guard).
    std::size_t maxDepth = 128;

    // Maximum number of decoded value/name nodes (compound amplification).
    std::size_t maxNodes = 2'000'000;

    // Maximum number of elements/entries declared by one Array/Vector/
    // Dictionary or dynamic object section.
    std::size_t maxContainerMembers = 1'000'000;

    // Maximum number of sealed trait members in one traits definition.
    std::size_t maxTraitMembers = 4'096;

    // Maximum inline byte length of one String/XML/ByteArray payload.
    std::size_t maxPayloadBytes = 64ull * 1024ull * 1024ull;

    // Validate that UTF-8-vr payloads are well-formed UTF-8.
    bool validateUtf8 = true;

    // Reject NUL bytes inside property keys, trait names and class names
    // (C-string truncation / type-mapping smuggling).
    bool rejectNulInNames = true;

    // Reject duplicate keys inside one Object/Dictionary and duplicate trait
    // member names.
    bool rejectDuplicateKeys = true;

    // Require every input byte to be consumed by the single AMF3 value.
    bool requireFullConsumption = true;

    // Optional trusted externalizable codec; empty => externalizable objects
    // are rejected with ErrorCode::ExternalizableDenied.
    ExternalizableHandler externalizableHandler;

    // Tighter preset for front-door deployment on hostile ingress.
    static ParseOptions hostile() {
        ParseOptions options;
        options.maxDepth = 64;
        options.maxNodes = 200'000;
        options.maxContainerMembers = 100'000;
        options.maxTraitMembers = 256;
        options.maxPayloadBytes = 16ull * 1024ull * 1024ull;
        return options;
    }
};

// Non-throwing result of parseSafe().
struct ParseOutcome {
    bool ok = false;
    Value value;
    ErrorInfo error;
    std::size_t consumed = 0;
};

}  // namespace amf3

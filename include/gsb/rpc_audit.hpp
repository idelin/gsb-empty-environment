// SPDX-License-Identifier: MIT
//
// gsb::rpc_audit — zero-dependency C++17 static audit library for DCE/RPC
// (MS-RPCE v5.0) PDU fragmentation and embedded NDR/NDR64 marshalling
// streams.  The library never executes target stubs: it only parses,
// reassembles and walks untrusted wire bytes against a host-supplied type
// schema and emits offset-annotated alerts.
//
// Public, embedding-facing API.  Standard C++17 only; no external deps.
#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace gsb::rpc {

// ---------------------------------------------------------------------------
// UUID (16 wire-order bytes, canonical 8-4-4-4-12 string form)
// ---------------------------------------------------------------------------
struct Uuid {
    std::array<std::uint8_t, 16> bytes{};

    static Uuid parse(const char* canonical);
    static Uuid parse(const std::string& canonical);
    std::string to_string() const;
    bool is_nil() const;
    bool operator==(const Uuid& other) const { return bytes == other.bytes; }
    bool operator!=(const Uuid& other) const { return !(*this == other); }
};

struct UuidHash {
    std::size_t operator()(const Uuid& u) const noexcept;
};

// Well-known NDR transfer syntaxes.
extern const Uuid NDR32_SYNTAX;  // 8a885d04-1ceb-11c9-9fe8-08002b104860
extern const Uuid NDR64_SYNTAX;  // 71710533-beba-4937-8319-b5dbef9ccc36

enum class NdrSyntax : std::uint8_t { Ndr32 = 0, Ndr64 = 1 };

// Returns Ndr32 for the NDR32 UUID, Ndr64 for the NDR64 UUID.  Unknown
// syntaxes yield false (callers decide whether to reject or default).
bool syntax_from_uuid(const Uuid& syntax_uuid, NdrSyntax& out);
const char* ndr_syntax_name(NdrSyntax syntax);

// ---------------------------------------------------------------------------
// DCE/RPC PDU vocabulary (MS-RPCE)
// ---------------------------------------------------------------------------
enum class PduType : std::uint8_t {
    Request = 0,
    Response = 2,
    Fault = 3,
    Bind = 11,
    BindAck = 12,
    AlterContext = 14,
    Unknown = 255,
};

PduType pdu_type_from_byte(std::uint8_t value);
const char* pdu_type_name(PduType type);
const char* pdu_type_name(std::uint8_t raw);

// pfc_flags bits.
constexpr std::uint8_t PFC_FIRST_FRAG = 0x01;
constexpr std::uint8_t PFC_LAST_FRAG = 0x02;
constexpr std::uint8_t PFC_CANCEL_PENDING = 0x04;
constexpr std::uint8_t PFC_CONC_MPX = 0x10;
constexpr std::uint8_t PFC_DID_NOT_EXECUTE = 0x20;
constexpr std::uint8_t PFC_MAYBE = 0x40;
constexpr std::uint8_t PFC_OBJECT_UUID = 0x80;

// RPC_C_AUTHN_LEVEL_* values carried by the sec_trailer common header.
enum class AuthLevel : std::uint8_t {
    Default = 0,
    None = 1,
    Connect = 2,
    Call = 3,
    Pkt = 4,
    PktIntegrity = 5,
    PktPrivacy = 6,
};
const char* auth_level_name(std::uint8_t level);

// ---------------------------------------------------------------------------
// Alerts
// ---------------------------------------------------------------------------
enum class AlertCode : std::uint32_t {
    None = 0,

    // PDU / fragmentation / session layer
    PduTruncated,
    BadRpcVersion,
    BadRpcMinorVersion,
    UnknownPtype,
    PfcReservedFlags,
    FragLengthUnderflow,        // frag_length < 16 + auth_length
    FragLengthExceedsBuffer,    // declared frag_length > bytes available
    AuthLengthInvalid,
    AuthVerifierTruncated,
    AuthLevelUnknown,
    AuthLevelFragmentMismatch,  // auth_level differs between fragments of one call
    PackedDrepMutation,         // packed_drep changed across fragments of a call
    DrepReservedBytesNonZero,
    FragmentWithoutFirst,
    DuplicateFirstFragment,
    FragmentAfterLast,
    CallIdReuse,
    CallIdInterleave,           // fragments of another call_id smuggle in mid-reassembly
    ReassemblyBudgetExceeded,
    PduBodyTooShort,
    BindContextMalformed,
    UnknownContextId,
    AlterContextSyntaxSwitch,   // Alter_Context changes negotiated transfer syntax
    AuthDowngrade,              // auth_level drops below session peak (e.g. 6 -> 1)
    AuthLevelTooLow,            // explicit policy minimum not met
    ZeroUuid,                   // nil UUID in a place that requires identity
    BlockedInterfaceOpnum,      // policy blocklist hit (interface UUID, opnum)

    // NDR / NDR64 marshalling layer
    NdrSyntaxUnknown,
    SchemaDepthExceeded,
    AlignmentPaddingNonZero,
    BufferOverrun,              // read would leave the audited buffer
    ArrayBoundsViolation,       // Offset + ActualCount > MaxCount (or overflow)
    CountSizeWrap,              // MaxCount * elem_size wraps 32/64-bit
    ArrayCountTooLarge,
    StringMissingTerminator,
    BadDiscriminant,
    InvalidEnumValue,
    TrailingBytes,
    PointerCycle,               // Full/Unique referent graph contains a cycle
    PointerAliasTypeMismatch,   // same Referent ID bound to different types
    DagBombBudgetExceeded,      // referent node/depth expansion over budget
    ContextHandleReservedNonZero,
    ContextHandleZeroUuid,
    ContextHandleCrossSession, // unknown handle or handle owned by another session
};

const char* alert_code_name(AlertCode code);

enum class Severity : std::uint8_t { Info = 0, Warning = 1, Error = 2, Critical = 3 };
const char* severity_name(Severity severity);
Severity default_severity(AlertCode code);

struct Alert {
    AlertCode code = AlertCode::None;
    Severity severity = Severity::Warning;
    std::string code_name;       // e.g. "ARRAY_BOUNDS_VIOLATION"
    std::string message;         // human readable, includes concrete values
    std::string type;            // NDR type name or PDU field, e.g. "Point[]"
    std::string path;            // schema field path, e.g. "ArrayReq.items"
    std::uint64_t offset = 0;     // offset in the audited unit (PDU or stub)
    std::uint32_t call_id = 0;   // originating RPC call id when known
    std::uint16_t context_id = 0; // originating presentation context when known

    bool is_error_or_worse() const {
        return severity == Severity::Error || severity == Severity::Critical;
    }
};

// ---------------------------------------------------------------------------
// Policy
// ---------------------------------------------------------------------------
struct BlockedOperation {
    Uuid interface_uuid;
    std::uint16_t opnum = 0;
    std::string reason;
};

struct AuditPolicy {
    // Maximum reassembled logical-PDU body bytes per call_id group.
    std::uint64_t max_reassembly_bytes = 16ull * 1024ull * 1024ull;
    // Maximum distinct Full-Pointer referent nodes tracked in one stub.
    std::uint64_t max_dag_nodes = 4096;
    // Maximum referent-graph path depth before treating expansion as a bomb.
    std::uint32_t max_pointer_depth = 256;
    // Hard cap on elements actually walked for a single array.
    std::uint64_t max_array_elements = 1'000'000ull;
    // Maximum nested schema depth (struct/union/pointer recursion).
    std::uint32_t max_schema_depth = 128;

    // Enforce contiguous, single-outstanding-call reassembly and flag
    // interleaved call_id fragments as smuggling.
    bool strict_call_order = true;
    // Require alignment padding octets to be zero.
    bool strict_padding_zero = true;
    // Flag bytes left after the root schema type is fully consumed.
    bool check_trailing_bytes = true;
    // Enforce 20-byte context-handle binding to the current session.
    bool enforce_handle_binding = true;
    // Track auth_level across the association and flag drops.
    bool track_auth_downgrade = true;
    // When > 0, every request/alter PDU must carry at least this level
    // (RPC_C_AUTHN_LEVEL_*). 0 disables the absolute minimum check.
    std::uint8_t min_auth_level = 0;

    std::vector<BlockedOperation> blocked_operations;

    void block_operation(const Uuid& interface_uuid, std::uint16_t opnum,
                        std::string reason = "high-risk (interface, opnum) blocked");
    bool is_blocked(const Uuid& interface_uuid, std::uint16_t opnum) const;
};

// ---------------------------------------------------------------------------
// Schema DSL — the "pattern" the NDR walker traverses.  Types are owned by
// NdrSchema and remain valid for the lifetime of the schema.
// ---------------------------------------------------------------------------
enum class TypeKind : std::uint8_t {
    Bool,
    Int8, UInt8,
    Int16, UInt16, WChar,
    Int32, UInt32, Enum,
    Int64, UInt64,
    Float32, Float64,
    String,
    Struct,
    Array,
    Union,
    UniquePointer,
    FullPointer,
    ContextHandle,
};

enum class ArrayKind : std::uint8_t {
    Fixed,              // count taken from schema, no wire counters
    Conformant,         // wire MaxCount + MaxCount elements
    Varying,            // wire Offset + ActualCount + ActualCount elements
    ConformantVarying,  // wire MaxCount, Offset, ActualCount + elements
};

struct Type;

struct Field {
    std::string name;
    const Type* type = nullptr;
};

struct UnionArm {
    std::int64_t discriminant = 0;
    std::string label;
    const Type* type = nullptr;  // arm payload type
};

struct Type {
    TypeKind kind = TypeKind::UInt32;
    std::string name;

    // Scalar wire width and natural alignment for NDR32-style layout.
    std::uint32_t wire_size = 4;
    std::uint32_t alignment = 4;

    // String / enum.
    bool wide_string = false;
    std::vector<std::int64_t> enum_values;

    // Struct.
    std::vector<Field> fields;

    // Array.
    ArrayKind array_kind = ArrayKind::Fixed;
    std::uint64_t fixed_count = 0;  // Fixed arrays
    std::uint64_t capacity = 0;     // schema MaxCount for Varying arrays
    const Type* element = nullptr;

    // Union (self-describing encapsulated form: discriminant is on the wire).
    std::uint32_t discriminant_width = 4;
    std::vector<UnionArm> arms;
    bool has_default_arm = false;
    std::int64_t default_discriminant = 0;

    // Pointer.
    const Type* pointee = nullptr;

    // Context handle optional interface hint.
    Uuid handle_interface{};
};

class NdrSchema {
public:
    const Type* boolean(std::string name = "bool");
    const Type* int8(std::string name = "int8");
    const Type* uint8(std::string name = "uint8");
    const Type* int16(std::string name = "int16");
    const Type* uint16(std::string name = "uint16");
    const Type* int32(std::string name = "int32");
    const Type* uint32(std::string name = "uint32");
    const Type* int64(std::string name = "int64");
    const Type* uint64(std::string name = "uint64");
    const Type* float32(std::string name = "float32");
    const Type* float64(std::string name = "float64");
    const Type* wchar(std::string name = "wchar");

    // Conformant NDR string: MaxCount code units followed by code units;
    // the final code unit must be NUL.
    const Type* string8(std::string name = "string");
    const Type* string16(std::string name = "wstring");

    const Type* enumeration(std::string name, std::vector<std::int64_t> values,
                            std::uint32_t width = 4);

    const Type* structure(std::string name, std::vector<Field> fields);

    const Type* fixed_array(const Type* element, std::uint64_t count,
                            std::string name = "fixed_array");
    const Type* conformant_array(const Type* element,
                                 std::string name = "conformant_array");
    const Type* varying_array(const Type* element, std::uint64_t capacity,
                              std::string name = "varying_array");
    const Type* conformant_varying_array(const Type* element,
                                         std::string name = "conformant_varying_array");

    const Type* unique_pointer(const Type* pointee, std::string name = "unique_ptr");
    const Type* full_pointer(const Type* pointee, std::string name = "full_ptr");
    const Type* context_handle(std::string name = "context_handle");

    const Type* union_type(std::string name, std::vector<UnionArm> arms,
                           std::uint32_t discriminant_width = 4,
                           std::int64_t default_discriminant = 0,
                           bool has_default = false);

    static Field field(std::string name, const Type* type);
    static UnionArm arm(std::int64_t discriminant, const Type* type,
                       std::string label = "");

    // Advanced use: retain ownership of a manually constructed Type and
    // return a mutable pointer (needed to wire recursive types).  Most
    // embedders should use the builder methods above.
    Type* store(std::unique_ptr<Type> type);

private:
    std::vector<std::unique_ptr<Type>> owned_;
};

struct OperationBinding {
    Uuid interface_uuid;
    std::uint16_t opnum = 0;
    std::string name;
    const Type* request = nullptr;
    const Type* response = nullptr;
};

// ---------------------------------------------------------------------------
// Audit report / auditor
// ---------------------------------------------------------------------------
struct AuditReport {
    std::vector<Alert> alerts;
    std::size_t pdu_count = 0;       // complete logical PDUs dispatched
    std::size_t fragment_count = 0;   // raw fragments consumed

    bool clean() const;               // no Error/Critical alerts
    bool has_code(AlertCode code) const;
    std::size_t count_code(AlertCode code) const;
    std::vector<const Alert*> find(AlertCode code) const;
};

class RpcAuditor {
public:
    RpcAuditor();
    explicit RpcAuditor(AuditPolicy policy);
    ~RpcAuditor();
    RpcAuditor(const RpcAuditor&) = delete;
    RpcAuditor& operator=(const RpcAuditor&) = delete;

    AuditPolicy& policy();
    const AuditPolicy& policy() const;
    NdrSchema& schema();

    // Bind an IDL root type to an (interface UUID, opnum) pair so Request /
    // Response stubs are walked automatically after context resolution.
    void register_operation(const Uuid& interface_uuid, std::uint16_t opnum,
                             const Type* request_type,
                             const Type* response_type = nullptr,
                             std::string name = "");
    const OperationBinding* find_operation(const Uuid& interface_uuid,
                                           std::uint16_t opnum) const;

    // Context-handle session registry.  Handles issued by a server (learned
    // from a prior audited response or provisioned by the host) are bound to
    // a session id; requests carrying handles owned by another session or
    // unknown handles raise ContextHandleCrossSession.
    void set_session(std::uint64_t session_id);
    std::uint64_t session() const;
    void learn_context_handle(const Uuid& handle_uuid,
                               std::uint64_t session_id = UINT64_MAX);
    void forget_context_handle(const Uuid& handle_uuid);

    // Clear reassembly / session state while keeping schema, policy and
    // operation bindings.
    void reset_session();

    // Stateful entry point: one captured PDU/fragment buffer (16-byte header
    // included).  Feed fragments of a call in capture order.
    AuditReport audit_pdu(const std::uint8_t* data, std::size_t len);
    AuditReport audit_pdu(const std::vector<std::uint8_t>& pdu);

    // Stateless convenience: a concatenation of back-to-back PDUs split by
    // the declared frag_length.
    AuditReport audit_capture(const std::uint8_t* data, std::size_t len);
    AuditReport audit_capture(const std::vector<std::uint8_t>& blob);

    // Direct schema-driven NDR/NDR64 stub audit (no PDU envelope).
    AuditReport audit_stub(const Type* root, NdrSyntax syntax,
                           const std::uint8_t* stub, std::size_t len,
                           const std::string& root_path = "stub",
                           bool little_endian = true);

    // Audit a request stub through a registered operation and explicit
    // transfer syntax (bypasses PDU context resolution).
    AuditReport audit_request_stub(const Uuid& interface_uuid,
                                   std::uint16_t opnum, NdrSyntax syntax,
                                   const std::uint8_t* stub, std::size_t len);

    struct ContextEntry {
        std::uint16_t cont_id = 0;
        Uuid abstract_syntax;
        Uuid transfer_syntax;
        std::uint32_t transfer_version = 0;
        bool altered = false;
    };
    const std::unordered_map<std::uint16_t, ContextEntry>& contexts() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// One-shot helper with default policy.
AuditReport audit_pdu_buffer(const std::vector<std::uint8_t>& pdu,
                             const AuditPolicy& policy = AuditPolicy{});

}  // namespace gsb::rpc

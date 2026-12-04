#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gsb::jser {

inline constexpr std::uint16_t STREAM_MAGIC = 0xACEDU;
inline constexpr std::uint16_t STREAM_VERSION = 0x0005U;
inline constexpr std::uint32_t TC_NULL = 0x70U;
inline constexpr std::uint32_t TC_REFERENCE = 0x71U;
inline constexpr std::uint32_t TC_CLASSDESC = 0x72U;
inline constexpr std::uint32_t TC_OBJECT = 0x73U;
inline constexpr std::uint32_t TC_STRING = 0x74U;
inline constexpr std::uint32_t TC_ARRAY = 0x75U;
inline constexpr std::uint32_t TC_CLASS = 0x76U;
inline constexpr std::uint32_t TC_BLOCKDATA = 0x77U;
inline constexpr std::uint32_t TC_ENDBLOCKDATA = 0x78U;
inline constexpr std::uint32_t TC_RESET = 0x79U;
inline constexpr std::uint32_t TC_BLOCKDATALONG = 0x7AU;
inline constexpr std::uint32_t TC_EXCEPTION = 0x7BU;
inline constexpr std::uint32_t TC_LONGSTRING = 0x7CU;
inline constexpr std::uint32_t TC_PROXYCLASSDESC = 0x7DU;
inline constexpr std::uint32_t TC_ENUM = 0x7EU;
inline constexpr std::uint32_t BASE_WIRE_HANDLE = 0x007E0000U;

inline constexpr std::uint8_t SC_WRITE_METHOD = 0x01U;
inline constexpr std::uint8_t SC_SERIALIZABLE = 0x02U;
inline constexpr std::uint8_t SC_EXTERNALIZABLE = 0x04U;
inline constexpr std::uint8_t SC_BLOCK_DATA = 0x08U;
inline constexpr std::uint8_t SC_ENUM = 0x10U;

enum class FindingSeverity {
    Info,
    Warning,
    Critical,
};

enum class FindingCode {
    None = 0,
    InvalidMagic,
    InvalidVersion,
    TruncatedStream,
    InvalidTypeCode,
    InvalidFieldDescriptor,
    UnclosedBlock,
    UnexpectedEndBlock,
    TrailingBytes,
    GadgetClassName,
    GadgetSerialUid,
    GadgetProxyInterface,
    ClassNotWhitelisted,
    FlagsConflict,
    EnumFieldsPresent,
    DuplicateFieldName,
    UnknownClassFlags,
    ReferenceOutOfRange,
    ForwardReference,
    HandleTypeMismatch,
    ClassCycle,
    ObjectCycle,
    DagAmplification,
    ArrayLengthRedline,
    NodeBudgetExceeded,
    DepthLimitExceeded,
    ResetDetected,
    ResetPolicyBlocked,
    ResetHandleReuse,
};

enum class Verdict {
    Allow,
    Review,
    Block,
};

enum class ResetPolicy {
    Audit,
    Ignore,
    Strict,
};

struct Finding {
    std::size_t offset = 0;
    FindingCode code = FindingCode::None;
    FindingSeverity severity = FindingSeverity::Info;
    std::string code_name;
    std::string message;
    std::string detail;
};

struct AuditConfig {
    bool enable_class_detection = true;
    bool enable_handle_detection = true;
    bool enable_resource_detection = true;
    bool enable_reset_detection = true;
    bool parallel_detectors = true;

    bool enforce_whitelist = false;
    std::vector<std::string> gadget_class_names = {
        "org.apache.commons.collections.functors.InvokerTransformer",
        "org.apache.commons.collections4.functors.InvokerTransformer",
        "org.apache.commons.collections.functors.ChainedTransformer",
        "org.apache.commons.collections4.functors.ChainedTransformer",
        "org.apache.commons.collections.functors.ConstantTransformer",
        "com.sun.rowset.JdbcRowSetImpl",
        "javax.management.BadAttributeValueExpException",
        "com.sun.org.apache.xalan.internal.xsltc.trax.TemplatesImpl",
        "org.springframework.beans.factory.ObjectFactory",
        "com.thoughtworks.xstream.XStream",
        "org.codehaus.groovy.runtime.ConvertedClosure",
    };
    std::vector<std::string> gadget_serial_uids;
    std::vector<std::string> gadget_proxy_interfaces = {
        "java.lang.reflect.InvocationHandler",
    };
    std::vector<std::string> allowed_class_prefixes;

    std::uint32_t max_recursion_depth = 256;
    std::uint64_t max_nodes = 200000;
    std::uint64_t max_array_length = 1000000;
    std::uint64_t max_dag_unfolded_occurrences = 2000000;
    double max_dag_amplification_ratio = 1024.0;
    std::uint32_t max_cycle_findings = 32;

    ResetPolicy reset_policy = ResetPolicy::Audit;
};

struct AuditStats {
    std::size_t input_bytes = 0;
    std::uint64_t handles_assigned = 0;
    std::uint64_t reset_count = 0;
    std::uint64_t class_descriptors = 0;
    std::uint64_t proxy_descriptors = 0;
    std::uint64_t objects = 0;
    std::uint64_t arrays = 0;
    std::uint64_t strings = 0;
    std::uint64_t class_values = 0;
    std::uint64_t enums = 0;
    std::uint64_t graph_nodes = 0;
    std::uint64_t graph_edges = 0;
    std::uint64_t max_parser_depth = 0;
    std::uint64_t max_array_length_seen = 0;
    std::uint64_t dag_distinct_nodes = 0;
    std::uint64_t dag_unfolded_occurrences = 0;
    double dag_amplification_ratio = 0.0;
    std::uint64_t max_dag_path_depth = 0;
};

struct AuditReport {
    bool parsed = false;
    Verdict verdict = Verdict::Block;
    std::vector<Finding> findings;
    AuditStats stats;

    bool has_code(FindingCode code) const;
    bool has_severity(FindingSeverity severity) const;
    bool blocked() const;
    std::string summary() const;
};

AuditReport audit_stream(const std::vector<std::uint8_t>& stream,
                         const AuditConfig& config = AuditConfig{});

AuditReport audit_stream(const std::uint8_t* data, std::size_t size,
                         const AuditConfig& config = AuditConfig{});

const char* finding_code_name(FindingCode code);
const char* finding_severity_name(FindingSeverity severity);
const char* verdict_name(Verdict verdict);

} // namespace gsb::jser

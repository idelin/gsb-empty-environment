#ifndef LNK_AUDIT_LNK_AUDIT_H
#define LNK_AUDIT_LNK_AUDIT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lnk_audit {

inline constexpr std::uint32_t kShellLinkHeaderSize = 0x4CU;

inline constexpr std::array<std::uint8_t, 16U> kShellLinkClsid{
    0x01U, 0x14U, 0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
    0xC0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x46U};

enum class ErrorCode {
    None,
    TruncatedHeader,
    InvalidHeaderSize,
    InvalidClsid,
    InvalidLinkFlags,
    InvalidFileAttributes,
    InvalidShowCommand,
    NonZeroReservedField,
    TruncatedIdList,
    InvalidIdListSize,
    InvalidItemIdSize,
    IdListOutOfBounds,
    MissingIdListTerminator,
    IdListSizeMismatch,
    TruncatedLinkInfo,
    InvalidLinkInfoSize,
    InvalidLinkInfoHeaderSize,
    InvalidLinkInfoFlags,
    LinkInfoOffsetOutOfBounds,
    InvalidVolumeId,
    InvalidNetworkLink,
    TruncatedString,
    StringMissingTerminator,
    StringEmbeddedNul,
    InvalidUtf16,
    TruncatedExtraData,
    InvalidExtraDataBlockSize,
    MissingExtraDataTerminator
};

const char* ToString(ErrorCode code) noexcept;

struct ParseError {
    ErrorCode code{ErrorCode::None};
    std::size_t offset{0U};
    std::string field;
    std::string message;
};

enum class Severity {
    Info,
    Warning,
    High,
    Critical
};

const char* ToString(Severity severity) noexcept;

enum class FieldKind {
    None,
    LinkTargetIdList,
    ItemId,
    LinkInfo,
    VolumeId,
    LinkInfoLocalBasePath,
    LinkInfoCommonPathSuffix,
    CommonNetworkRelativeLink,
    CommonNetName,
    CommonDeviceName,
    NameString,
    RelativePathString,
    WorkingDirectoryString,
    ArgumentsString,
    IconLocationString,
    EnvironmentTargetAnsi,
    EnvironmentTargetUnicode,
    IconEnvironmentTargetAnsi,
    IconEnvironmentTargetUnicode,
    TrackerMachineId,
    PropertyStore,
    ExtraDataTerminator,
    TrailingData
};

const char* ToString(FieldKind field) noexcept;

enum class FindingCode {
    RemoteUncTarget,
    RemoteUrlTarget,
    InterpreterInvocation,
    WhitespacePadding,
    ExtraTargetEncodingMismatch,
    DoubleSidedDeception,
    TrailingPolyglot,
    NonCanonicalExtraDataTerminator
};

const char* ToString(FindingCode code) noexcept;

struct Finding {
    FindingCode code{FindingCode::RemoteUncTarget};
    Severity severity{Severity::High};
    FieldKind field{FieldKind::None};
    std::size_t offset{0U};
    std::size_t length{0U};
    std::string detail;
};

struct AuditOptions {
    std::size_t whitespace_run_threshold{64U};
};

struct AuditReport {
    std::vector<Finding> findings;

    bool has_finding(FindingCode code) const noexcept;
    bool requires_blocking() const noexcept;
};

struct DecodedString {
    std::string utf8;
    std::string raw;
    bool unicode{false};
    std::size_t offset{0U};
};

struct ShellLinkHeader {
    std::uint32_t header_size{0U};
    std::array<std::uint8_t, 16U> link_clsid{};
    std::uint32_t link_flags{0U};
    std::uint32_t file_attributes{0U};
    std::uint64_t creation_time{0U};
    std::uint64_t access_time{0U};
    std::uint64_t write_time{0U};
    std::uint32_t file_size{0U};
    std::int32_t icon_index{0};
    std::uint32_t show_command{0U};
    std::uint16_t hot_key{0U};
    std::uint16_t reserved1{0U};
    std::uint32_t reserved2{0U};
    std::uint32_t reserved3{0U};
};

struct ItemId {
    std::uint16_t item_id_size{0U};
    std::size_t offset{0U};
    std::vector<std::uint8_t> data;
};

struct LinkTargetIdList {
    std::uint16_t id_list_size{0U};
    std::size_t offset{0U};
    std::vector<ItemId> items;
};

struct VolumeId {
    std::uint32_t volume_id_size{0U};
    std::uint32_t drive_type{0U};
    std::uint32_t drive_serial_number{0U};
    std::optional<DecodedString> label_ansi;
    std::optional<DecodedString> label_unicode;
};

struct CommonNetworkRelativeLink {
    std::uint32_t link_size{0U};
    std::uint32_t flags{0U};
    std::uint32_t network_provider_type{0U};
    std::optional<DecodedString> net_name_ansi;
    std::optional<DecodedString> net_name_unicode;
    std::optional<DecodedString> device_name_ansi;
    std::optional<DecodedString> device_name_unicode;

    const DecodedString* net_name() const noexcept;
};

struct LinkInfo {
    std::uint32_t link_info_size{0U};
    std::uint32_t link_info_header_size{0U};
    std::uint32_t flags{0U};
    std::optional<VolumeId> volume_id;
    std::optional<CommonNetworkRelativeLink> network_link;
    std::optional<DecodedString> local_base_path_ansi;
    std::optional<DecodedString> local_base_path_unicode;
    std::optional<DecodedString> common_path_suffix_ansi;
    std::optional<DecodedString> common_path_suffix_unicode;

    const DecodedString* local_base_path() const noexcept;
    const DecodedString* common_path_suffix() const noexcept;
};

struct StringData {
    FieldKind field{FieldKind::None};
    std::uint16_t character_count{0U};
    bool unicode{false};
    std::size_t offset{0U};
    DecodedString value;
};

struct EnvironmentDataBlock {
    DecodedString target_ansi;
    DecodedString target_unicode;
};

struct TrackerDataBlock {
    std::uint32_t length{0U};
    std::uint32_t version{0U};
    std::array<std::uint8_t, 16U> machine_id{};
    std::string machine_id_name;
    std::vector<std::uint8_t> droid;
    std::vector<std::uint8_t> droid_birth;
};

enum class ExtraBlockKind {
    EnvironmentVariable,
    IconEnvironment,
    Tracker,
    PropertyStore,
    Unknown
};

const char* ToString(ExtraBlockKind kind) noexcept;

struct ExtraDataBlock {
    std::uint32_t block_size{0U};
    std::uint32_t signature{0U};
    ExtraBlockKind kind{ExtraBlockKind::Unknown};
    std::size_t offset{0U};
    std::vector<std::uint8_t> payload;
    std::optional<EnvironmentDataBlock> environment;
    std::optional<TrackerDataBlock> tracker;
};

struct ExtraData {
    std::vector<ExtraDataBlock> blocks;
    bool has_terminator{false};
    std::uint32_t terminator_value{0U};
    std::size_t terminator_offset{0U};
    std::size_t trailing_offset{0U};
    std::size_t trailing_size{0U};
};

struct ParsedShellLink {
    ShellLinkHeader header;
    std::optional<LinkTargetIdList> id_list;
    std::optional<LinkInfo> link_info;
    std::vector<StringData> strings;
    ExtraData extra_data;

    const StringData* find_string(FieldKind field) const noexcept;
};

struct ParseResult {
    bool ok{false};
    std::optional<ParsedShellLink> link;
    ParseError error;
};

ParseResult Parse(const std::uint8_t* data, std::size_t size);
ParseResult Parse(const std::vector<std::uint8_t>& data);

AuditReport Audit(const ParsedShellLink& link,
                  const AuditOptions& options = AuditOptions{});

struct AnalysisResult {
    ParseResult parse;
    AuditReport audit;

    bool should_block() const noexcept;
};

AnalysisResult Analyze(const std::uint8_t* data, std::size_t size,
                       const AuditOptions& options = AuditOptions{});
AnalysisResult Analyze(const std::vector<std::uint8_t>& data,
                       const AuditOptions& options = AuditOptions{});

}  // namespace lnk_audit

#endif  // LNK_AUDIT_LNK_AUDIT_H

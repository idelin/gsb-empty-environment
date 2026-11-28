#include "lnk_audit/lnk_audit.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using lnk_audit::AnalysisResult;
using lnk_audit::DecodedString;
using lnk_audit::ErrorCode;
using lnk_audit::FieldKind;
using lnk_audit::FindingCode;
using lnk_audit::ParsedShellLink;

constexpr std::uint32_t kHasIdList = 0x00000001U;
constexpr std::uint32_t kHasLinkInfo = 0x00000002U;
constexpr std::uint32_t kHasName = 0x00000004U;
constexpr std::uint32_t kHasRelativePath = 0x00000008U;
constexpr std::uint32_t kHasWorkingDir = 0x00000010U;
constexpr std::uint32_t kHasArguments = 0x00000020U;
constexpr std::uint32_t kHasIconLocation = 0x00000040U;
constexpr std::uint32_t kIsUnicode = 0x00000080U;

void Check(bool condition, const char* expression, const char* file,
           int line) {
    if (!condition) {
        throw std::runtime_error(std::string(file) + ":" +
                                 std::to_string(line) +
                                 ": check failed: " + expression);
    }
}

#define CHECK(expression) Check((expression), #expression, __FILE__, __LINE__)

void PutU16(std::vector<std::uint8_t>& output, std::size_t offset,
            std::uint16_t value) {
    if (offset + 2U > output.size()) {
        throw std::runtime_error("PutU16 out of range");
    }
    output[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    output[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void PutU32(std::vector<std::uint8_t>& output, std::size_t offset,
            std::uint32_t value) {
    if (offset + 4U > output.size()) {
        throw std::runtime_error("PutU32 out of range");
    }
    output[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    output[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    output[offset + 2U] =
        static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    output[offset + 3U] =
        static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void AppendU16(std::vector<std::uint8_t>& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    output.push_back(
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void AppendU32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    output.push_back(
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(
        static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    output.push_back(
        static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

void AppendBytes(std::vector<std::uint8_t>& output,
                 const std::vector<std::uint8_t>& bytes) {
    output.insert(output.end(), bytes.begin(), bytes.end());
}

void AppendAscii(std::vector<std::uint8_t>& output,
                 const std::string& text) {
    output.insert(output.end(), text.begin(), text.end());
}

void AppendUtf16(std::vector<std::uint8_t>& output,
                 const std::string& text) {
    for (const char character : text) {
        AppendU16(output, static_cast<std::uint16_t>(
                              static_cast<unsigned char>(character)));
    }
}

std::vector<std::uint8_t> MakeHeader(std::uint32_t flags,
                                     std::uint32_t file_attributes = 0x20U) {
    std::vector<std::uint8_t> header(76U, 0U);
    PutU32(header, 0U, 0x4CU);
    for (std::size_t index = 0U;
         index < lnk_audit::kShellLinkClsid.size(); ++index) {
        header[4U + index] = lnk_audit::kShellLinkClsid[index];
    }
    PutU32(header, 20U, flags);
    PutU32(header, 24U, file_attributes);
    PutU32(header, 52U, 1024U);
    PutU32(header, 60U, 1U);
    return header;
}

void AppendUnicodeString(std::vector<std::uint8_t>& output,
                         const std::string& text) {
    AppendU16(output,
              static_cast<std::uint16_t>(text.size()));
    AppendUtf16(output, text);
}

void AppendAnsiString(std::vector<std::uint8_t>& output,
                      const std::string& text) {
    AppendU16(output,
              static_cast<std::uint16_t>(text.size()));
    AppendAscii(output, text);
}

std::vector<std::uint8_t> MakeIdList() {
    std::vector<std::uint8_t> result;
    AppendU16(result, 5U);
    result.push_back(0x01U);
    result.push_back(0x02U);
    result.push_back(0x03U);
    AppendU16(result, 0U);
    return result;
}

std::vector<std::uint8_t> MakeLocalLinkInfo(const std::string& path) {
    std::vector<std::uint8_t> volume;
    AppendU32(volume, 28U);
    AppendU32(volume, 3U);
    AppendU32(volume, 0x12345678U);
    AppendU32(volume, 0x10U);
    AppendAscii(volume, "Local Disk");
    volume.push_back(0U);
    volume.push_back(0U);

    const std::size_t volume_offset = 0x1CU;
    const std::size_t local_path_offset = volume_offset + volume.size();
    const std::size_t link_info_size =
        local_path_offset + path.size() + 1U;

    std::vector<std::uint8_t> link_info(0x1CU, 0U);
    PutU32(link_info, 0U,
           static_cast<std::uint32_t>(link_info_size));
    PutU32(link_info, 4U, 0x1CU);
    PutU32(link_info, 8U, 0x01U);
    PutU32(link_info, 12U,
           static_cast<std::uint32_t>(volume_offset));
    PutU32(link_info, 16U,
           static_cast<std::uint32_t>(local_path_offset));
    AppendBytes(link_info, volume);
    AppendAscii(link_info, path);
    link_info.push_back(0U);
    return link_info;
}

std::vector<std::uint8_t> MakeUnicodeLocalLinkInfo(
    const std::string& path) {
    std::vector<std::uint8_t> volume;
    AppendU32(volume, 18U);
    AppendU32(volume, 3U);
    AppendU32(volume, 0x12345678U);
    AppendU32(volume, 0x10U);
    AppendAscii(volume, "C");
    volume.push_back(0U);

    const std::size_t volume_offset = 0x24U;
    const std::size_t local_path_offset = volume_offset + volume.size();
    const std::size_t local_path_unicode_offset =
        local_path_offset + path.size() + 1U;
    const std::size_t link_info_size =
        local_path_unicode_offset + (path.size() + 1U) * 2U;

    std::vector<std::uint8_t> link_info(0x24U, 0U);
    PutU32(link_info, 0U,
           static_cast<std::uint32_t>(link_info_size));
    PutU32(link_info, 4U, 0x24U);
    PutU32(link_info, 8U, 0x01U);
    PutU32(link_info, 12U,
           static_cast<std::uint32_t>(volume_offset));
    PutU32(link_info, 16U,
           static_cast<std::uint32_t>(local_path_offset));
    PutU32(link_info, 28U,
           static_cast<std::uint32_t>(local_path_unicode_offset));
    AppendBytes(link_info, volume);
    AppendAscii(link_info, path);
    link_info.push_back(0U);
    AppendUtf16(link_info, path);
    AppendU16(link_info, 0U);
    return link_info;
}

std::vector<std::uint8_t> MakeNetworkLinkInfo(
    const std::string& net_name, const std::string& suffix) {
    std::vector<std::uint8_t> network;
    const std::uint32_t network_size =
        static_cast<std::uint32_t>(0x14U + net_name.size() + 1U);
    AppendU32(network, network_size);
    AppendU32(network, 0U);
    AppendU32(network, 0x14U);
    AppendU32(network, 0U);
    AppendU32(network, 0U);
    AppendAscii(network, net_name);
    network.push_back(0U);

    const std::size_t network_offset = 0x1CU;
    const std::size_t suffix_offset =
        network_offset + network.size();
    const std::size_t link_info_size =
        suffix_offset + suffix.size() + 1U;
    std::vector<std::uint8_t> link_info(0x1CU, 0U);
    PutU32(link_info, 0U,
           static_cast<std::uint32_t>(link_info_size));
    PutU32(link_info, 4U, 0x1CU);
    PutU32(link_info, 8U, 0x02U);
    PutU32(link_info, 12U, 0U);
    PutU32(link_info, 16U, 0U);
    PutU32(link_info, 20U,
           static_cast<std::uint32_t>(network_offset));
    PutU32(link_info, 24U,
           static_cast<std::uint32_t>(suffix_offset));
    AppendBytes(link_info, network);
    AppendAscii(link_info, suffix);
    link_info.push_back(0U);
    return link_info;
}

void WriteFixedAnsi(std::vector<std::uint8_t>& output, std::size_t offset,
                    std::size_t width, const std::string& text) {
    if (text.size() + 1U > width) {
        throw std::runtime_error("fixed ANSI text is too long");
    }
    for (std::size_t index = 0U; index < text.size(); ++index) {
        output[offset + index] =
            static_cast<std::uint8_t>(text[index]);
    }
}

void WriteFixedUtf16(std::vector<std::uint8_t>& output, std::size_t offset,
                     std::size_t width, const std::string& text) {
    if ((width % 2U) != 0U || (text.size() + 1U) * 2U > width) {
        throw std::runtime_error("fixed UTF-16 text is too long");
    }
    for (std::size_t index = 0U; index < text.size(); ++index) {
        PutU16(output, offset + index * 2U,
               static_cast<std::uint16_t>(
                   static_cast<unsigned char>(text[index])));
    }
}

std::vector<std::uint8_t> MakeEnvironmentBlock(
    const std::string& ansi_target, const std::string& unicode_target,
    std::uint32_t signature = 0xA0000001U) {
    std::vector<std::uint8_t> block(0x314U, 0U);
    PutU32(block, 0U, 0x314U);
    PutU32(block, 4U, signature);
    WriteFixedAnsi(block, 8U, 260U, ansi_target);
    WriteFixedUtf16(block, 268U, 520U, unicode_target);
    return block;
}

std::vector<std::uint8_t> MakeTrackerBlock() {
    std::vector<std::uint8_t> block(0x60U, 0U);
    PutU32(block, 0U, 0x60U);
    PutU32(block, 4U, 0xA0000003U);
    PutU32(block, 8U, 0x58U);
    PutU32(block, 12U, 0U);
    WriteFixedAnsi(block, 16U, 16U, "PC-01");
    return block;
}

std::vector<std::uint8_t> MakePropertyStoreBlock() {
    std::vector<std::uint8_t> block(16U, 0U);
    PutU32(block, 0U, 16U);
    PutU32(block, 4U, 0xA0000009U);
    for (std::size_t index = 8U; index < block.size(); ++index) {
        block[index] = static_cast<std::uint8_t>(index);
    }
    return block;
}

std::vector<std::uint8_t> MakeUnknownBlock() {
    std::vector<std::uint8_t> block(12U, 0U);
    PutU32(block, 0U, 12U);
    PutU32(block, 4U, 0xDEADBEEFU);
    block[8U] = 0x11U;
    block[9U] = 0x22U;
    block[10U] = 0x33U;
    block[11U] = 0x44U;
    return block;
}

void AppendTerminator(std::vector<std::uint8_t>& output) {
    AppendU32(output, 0U);
}

void TestLegalLocalLink() {
    const std::uint32_t flags =
        kHasIdList | kHasLinkInfo | kHasName | kHasRelativePath |
        kHasWorkingDir | kHasArguments | kHasIconLocation | kIsUnicode;
    std::vector<std::uint8_t> data = MakeHeader(flags);
    const std::vector<std::uint8_t> id_list = MakeIdList();
    AppendU16(data, static_cast<std::uint16_t>(id_list.size()));
    AppendBytes(data, id_list);
    AppendBytes(data, MakeLocalLinkInfo(
                          "C:\\Program Files\\Acme\\acme.exe"));
    AppendUnicodeString(data, "Acme Viewer");
    AppendUnicodeString(data, "acme.exe");
    AppendUnicodeString(data, "C:\\Program Files\\Acme");
    AppendUnicodeString(data, "\"--profile\" \"C:\\Data\"");
    AppendUnicodeString(data, "C:\\Windows\\System32\\shell32.dll");
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.parse.link.has_value());
    const ParsedShellLink& link = *result.parse.link;
    CHECK(link.header.link_flags == flags);
    CHECK(link.id_list.has_value());
    CHECK(link.id_list->items.size() == 1U);
    CHECK(link.id_list->items[0].data.size() == 3U);
    CHECK(link.link_info.has_value());
    CHECK(link.link_info->volume_id.has_value());
    CHECK(link.link_info->volume_id->label_ansi.has_value());
    CHECK(link.link_info->local_base_path() != nullptr);
    CHECK(link.link_info->local_base_path()->utf8 ==
          "C:\\Program Files\\Acme\\acme.exe");
    CHECK(link.strings.size() == 5U);
    CHECK(link.find_string(FieldKind::ArgumentsString) != nullptr);
    CHECK(link.find_string(FieldKind::IconLocationString) != nullptr);
    CHECK(link.extra_data.has_terminator);
    CHECK(link.extra_data.trailing_size == 0U);
    CHECK(!result.audit.requires_blocking());
    CHECK(!result.should_block());
}

void TestHeaderValidation() {
    std::vector<std::uint8_t> data = MakeHeader(0U);
    PutU32(data, 0U, 0x4DU);
    CHECK(lnk_audit::Parse(data).error.code ==
          ErrorCode::InvalidHeaderSize);

    data = MakeHeader(0U);
    data[4U] = 0x00U;
    CHECK(lnk_audit::Parse(data).error.code == ErrorCode::InvalidClsid);

    data = MakeHeader(0U);
    PutU32(data, 20U, 0x08000000U);
    CHECK(lnk_audit::Parse(data).error.code ==
          ErrorCode::InvalidLinkFlags);

    data = MakeHeader(0U);
    PutU32(data, 24U, 0x80000000U);
    CHECK(lnk_audit::Parse(data).error.code ==
          ErrorCode::InvalidFileAttributes);

    data = MakeHeader(0U);
    PutU32(data, 60U, 2U);
    CHECK(lnk_audit::Parse(data).error.code ==
          ErrorCode::InvalidShowCommand);

    data = MakeHeader(0U);
    PutU32(data, 68U, 1U);
    CHECK(lnk_audit::Parse(data).error.code ==
          ErrorCode::NonZeroReservedField);
}

void TestUnicodeLinkInfo() {
    const std::string path =
        "C:\\Program Files\\Acme\\acme.exe";
    std::vector<std::uint8_t> data = MakeHeader(kHasLinkInfo);
    AppendBytes(data, MakeUnicodeLocalLinkInfo(path));
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.parse.link.has_value());
    CHECK(result.parse.link->link_info.has_value());
    const auto& info = *result.parse.link->link_info;
    CHECK(info.local_base_path_ansi.has_value());
    CHECK(info.local_base_path_unicode.has_value());
    CHECK(info.local_base_path() != nullptr);
    CHECK(info.local_base_path()->unicode);
    CHECK(info.local_base_path()->utf8 == path);
    CHECK(!result.should_block());
}

void TestRemoteUncIcon() {
    std::vector<std::uint8_t> data = MakeHeader(kHasIconLocation);
    AppendAnsiString(data, "\\\\evil\\share\\a.ico");
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.audit.has_finding(FindingCode::RemoteUncTarget));
    const auto& findings = result.audit.findings;
    CHECK(!findings.empty());
    CHECK(findings[0].field == FieldKind::IconLocationString);
    CHECK(findings[0].offset == 78U);
    CHECK(findings[0].length == std::string("\\\\evil\\share\\a.ico").size());
    CHECK(result.should_block());
}

void TestWhitespacePadding() {
    const std::string arguments =
        "calc.exe" + std::string(80U, ' ') + "-c remote";
    std::vector<std::uint8_t> data =
        MakeHeader(kHasArguments | kIsUnicode);
    AppendUnicodeString(data, arguments);
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.audit.has_finding(FindingCode::WhitespacePadding));
    bool checked = false;
    for (const auto& finding : result.audit.findings) {
        if (finding.code == FindingCode::WhitespacePadding) {
            CHECK(finding.offset == 78U + 8U * 2U);
            CHECK(finding.length == 80U * 2U);
            checked = true;
        }
    }
    CHECK(checked);
    CHECK(result.should_block());
}

void TestAnsiNewlinePadding() {
    const std::string arguments =
        "cmd" + std::string(70U, '\n') + "/c whoami";
    std::vector<std::uint8_t> data = MakeHeader(kHasArguments);
    AppendAnsiString(data, arguments);
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.audit.has_finding(FindingCode::WhitespacePadding));
    bool checked = false;
    for (const auto& finding : result.audit.findings) {
        if (finding.code == FindingCode::WhitespacePadding) {
            CHECK(finding.offset == 78U + 3U);
            CHECK(finding.length == 70U);
            checked = true;
        }
    }
    CHECK(checked);
    CHECK(result.should_block());
}

void TestRemoteUrlAndInterpreter() {
    std::vector<std::uint8_t> url_data =
        MakeHeader(kHasIconLocation);
    AppendAnsiString(url_data, "https://evil.example/a.ico");
    AppendTerminator(url_data);
    const AnalysisResult url_result = lnk_audit::Analyze(url_data);
    CHECK(url_result.parse.ok);
    CHECK(url_result.audit.has_finding(FindingCode::RemoteUrlTarget));
    CHECK(url_result.should_block());

    std::vector<std::uint8_t> interpreter_data =
        MakeHeader(kHasArguments);
    AppendAnsiString(interpreter_data,
                     "%COMSPEC% /c powershell -EncodedCommand AAAA");
    AppendTerminator(interpreter_data);
    const AnalysisResult interpreter_result =
        lnk_audit::Analyze(interpreter_data);
    CHECK(interpreter_result.parse.ok);
    CHECK(interpreter_result.audit.has_finding(
        FindingCode::InterpreterInvocation));
    CHECK(interpreter_result.should_block());
}

void TestIdListLengthOverflow() {
    std::vector<std::uint8_t> data = MakeHeader(kHasIdList);
    AppendU16(data, 64U);
    AppendU16(data, 4U);
    AppendU16(data, 0U);
    const auto result = lnk_audit::Parse(data);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::TruncatedIdList);
    CHECK(result.error.offset == 76U);
}

void TestLinkInfoOffsetOutOfBounds() {
    std::vector<std::uint8_t> data = MakeHeader(kHasLinkInfo);
    std::vector<std::uint8_t> link_info(0x20U, 0U);
    PutU32(link_info, 0U, 0x20U);
    PutU32(link_info, 4U, 0x1CU);
    PutU32(link_info, 8U, 0x01U);
    PutU32(link_info, 12U, 0x1CU);
    PutU32(link_info, 16U, 0x100U);
    AppendBytes(data, link_info);
    const auto result = lnk_audit::Parse(data);
    CHECK(!result.ok);
    CHECK(result.error.code == ErrorCode::LinkInfoOffsetOutOfBounds);
    CHECK(result.error.offset == 76U + 16U);
}

void TestEnvironmentDoubleSidedDeception() {
    const std::string local_icon =
        "C:\\Windows\\System32\\shell32.dll";
    const std::string remote_icon = "\\\\evil\\share\\a.ico";
    std::vector<std::uint8_t> data =
        MakeHeader(kHasIconLocation | kIsUnicode);
    AppendUnicodeString(data, local_icon);
    AppendBytes(data, MakeEnvironmentBlock(local_icon, remote_icon));
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.parse.link.has_value());
    CHECK(result.parse.link->extra_data.blocks.size() == 1U);
    CHECK(result.parse.link->extra_data.blocks[0].kind ==
          lnk_audit::ExtraBlockKind::EnvironmentVariable);
    CHECK(result.parse.link->extra_data.blocks[0].environment.has_value());
    CHECK(result.parse.link->extra_data.blocks[0]
              .environment->target_unicode.utf8 == remote_icon);
    CHECK(result.audit.has_finding(FindingCode::RemoteUncTarget));
    CHECK(result.audit.has_finding(
        FindingCode::ExtraTargetEncodingMismatch));
    CHECK(result.audit.has_finding(FindingCode::DoubleSidedDeception));
    CHECK(result.should_block());
}

void TestIconEnvironmentBlock() {
    const std::string remote = "\\\\evil\\share\\a.ico";
    std::vector<std::uint8_t> data = MakeHeader(0U);
    AppendBytes(data,
                MakeEnvironmentBlock(remote, remote, 0xA0000007U));
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.parse.link.has_value());
    CHECK(result.parse.link->extra_data.blocks.size() == 1U);
    CHECK(result.parse.link->extra_data.blocks[0].kind ==
          lnk_audit::ExtraBlockKind::IconEnvironment);
    CHECK(result.audit.has_finding(FindingCode::RemoteUncTarget));
    bool checked = false;
    for (const auto& finding : result.audit.findings) {
        if (finding.code == FindingCode::RemoteUncTarget &&
            finding.field == FieldKind::IconEnvironmentTargetUnicode) {
            checked = true;
        }
    }
    CHECK(checked);
    CHECK(result.should_block());
}

void TestExtraDataBlockKinds() {
    std::vector<std::uint8_t> data = MakeHeader(0U);
    AppendBytes(data, MakeTrackerBlock());
    AppendBytes(data, MakePropertyStoreBlock());
    AppendBytes(data, MakeUnknownBlock());
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.parse.link.has_value());
    const auto& blocks = result.parse.link->extra_data.blocks;
    CHECK(blocks.size() == 3U);
    CHECK(blocks[0].kind == lnk_audit::ExtraBlockKind::Tracker);
    CHECK(blocks[0].tracker.has_value());
    CHECK(blocks[0].tracker->length == 0x58U);
    CHECK(blocks[0].tracker->version == 0U);
    CHECK(blocks[0].tracker->machine_id[0] ==
          static_cast<std::uint8_t>('P'));
    CHECK(blocks[0].tracker->machine_id_name == "PC-01");
    CHECK(blocks[0].tracker->droid.size() == 32U);
    CHECK(blocks[0].tracker->droid_birth.size() == 32U);
    CHECK(blocks[1].kind == lnk_audit::ExtraBlockKind::PropertyStore);
    CHECK(blocks[1].payload.size() == 8U);
    CHECK(blocks[1].payload[0] == 8U);
    CHECK(blocks[2].kind == lnk_audit::ExtraBlockKind::Unknown);
    CHECK(blocks[2].payload.size() == 4U);
    CHECK(blocks[2].payload[0] == 0x11U);
    CHECK(!result.should_block());
}

void TestTrailingPolyglot() {
    std::vector<std::uint8_t> data = MakeHeader(0U);
    AppendTerminator(data);
    const std::vector<std::uint8_t> payload{
        0x4DU, 0x5AU, 0x90U, 0x00U, 0x03U, 0x00U, 0x00U, 0x00U};
    AppendBytes(data, payload);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.parse.link.has_value());
    CHECK(result.parse.link->extra_data.has_terminator);
    CHECK(result.parse.link->extra_data.terminator_offset == 76U);
    CHECK(result.parse.link->extra_data.trailing_offset == 80U);
    CHECK(result.parse.link->extra_data.trailing_size == payload.size());
    CHECK(result.audit.has_finding(FindingCode::TrailingPolyglot));
    bool checked = false;
    for (const auto& finding : result.audit.findings) {
        if (finding.code == FindingCode::TrailingPolyglot) {
            CHECK(finding.offset == 80U);
            CHECK(finding.length == payload.size());
            CHECK(finding.severity == lnk_audit::Severity::Critical);
            checked = true;
        }
    }
    CHECK(checked);
    CHECK(result.should_block());
}

void TestCommonNetworkRelativeLink() {
    const std::string net_name = "\\\\evil\\share";
    std::vector<std::uint8_t> data = MakeHeader(kHasLinkInfo);
    AppendBytes(data, MakeNetworkLinkInfo(net_name, "a.ico"));
    AppendTerminator(data);

    const AnalysisResult result = lnk_audit::Analyze(data);
    CHECK(result.parse.ok);
    CHECK(result.parse.link.has_value());
    CHECK(result.parse.link->link_info.has_value());
    CHECK(result.parse.link->link_info->network_link.has_value());
    const DecodedString* parsed_net_name =
        result.parse.link->link_info->network_link->net_name();
    CHECK(parsed_net_name != nullptr);
    CHECK(parsed_net_name->utf8 == net_name);
    CHECK(result.parse.link->link_info->common_path_suffix() != nullptr);
    CHECK(result.parse.link->link_info->common_path_suffix()->utf8 ==
          "a.ico");
    CHECK(result.audit.has_finding(FindingCode::RemoteUncTarget));
    CHECK(result.should_block());
}

struct TestCase {
    const char* name;
    void (*function)();
};

}  // namespace

int main() {
    const TestCase tests[] = {
        {"legal local link", TestLegalLocalLink},
        {"header validation", TestHeaderValidation},
        {"LinkInfo unicode path", TestUnicodeLinkInfo},
        {"remote UNC icon", TestRemoteUncIcon},
        {"whitespace padding", TestWhitespacePadding},
        {"ANSI newline padding", TestAnsiNewlinePadding},
        {"remote URL and interpreter", TestRemoteUrlAndInterpreter},
        {"IDList length overflow", TestIdListLengthOverflow},
        {"LinkInfo offset out of bounds", TestLinkInfoOffsetOutOfBounds},
        {"environment double-sided deception",
         TestEnvironmentDoubleSidedDeception},
        {"icon environment block", TestIconEnvironmentBlock},
        {"ExtraData block kinds", TestExtraDataBlockKinds},
        {"trailing polyglot", TestTrailingPolyglot},
        {"CommonNetworkRelativeLink", TestCommonNetworkRelativeLink},
    };

    int failures = 0;
    for (const TestCase& test : tests) {
        try {
            test.function();
            std::cout << "PASS " << test.name << '\n';
        } catch (const std::exception& exception) {
            ++failures;
            std::cerr << "FAIL " << test.name << ": "
                      << exception.what() << '\n';
        }
    }
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}

#include "aaudit/aaudit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using aaudit::ByteView;

int g_failures = 0;

#define EXPECT(condition)                                                        \
    do {                                                                         \
        if (!(condition)) {                                                      \
            std::cerr << __FILE__ << ":" << __LINE__ << ": expectation failed: " \
                      << #condition << "\n";                                     \
            ++g_failures;                                                        \
        }                                                                        \
    } while (false)

#define EXPECT_STATUS(expression, expected_code)                                  \
    do {                                                                          \
        const ::aaudit::Status status_result = (expression);                      \
        if (status_result.ok()) {                                                 \
            std::cerr << __FILE__ << ":" << __LINE__                              \
                      << ": expected failure " << #expected_code << " from "       \
                      << #expression << "\n";                                     \
            ++g_failures;                                                         \
        } else if (status_result.error().code != (expected_code)) {               \
            std::cerr << __FILE__ << ":" << __LINE__ << ": expected "             \
                      << ::aaudit::error_code_name(expected_code) << ", got "      \
                      << ::aaudit::error_code_name(status_result.error().code)     \
                      << " (" << status_result.error().message << ")\n";           \
            ++g_failures;                                                         \
        }                                                                         \
    } while (false)

void write_u16(std::vector<std::uint8_t>& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void write_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    bytes.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void write_u16_at(std::vector<std::uint8_t>& bytes, std::size_t offset,
                  std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes[offset + 1U] = static_cast<std::uint8_t>(value & 0xFFU);
}

void write_u32_at(std::vector<std::uint8_t>& bytes, std::size_t offset,
                  std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    bytes[offset + 1U] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    bytes[offset + 2U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    bytes[offset + 3U] = static_cast<std::uint8_t>(value & 0xFFU);
}

void pad_to_eight(std::vector<std::uint8_t>& bytes) {
    while ((bytes.size() % 8U) != 0U) {
        bytes.push_back(0U);
    }
}

class Trie {
public:
    Trie() { nodes_.emplace_back(); }

    void add(std::string_view path, std::uint32_t access) {
        std::uint32_t state = 0;
        for (char character : path) {
            const std::uint8_t byte = static_cast<std::uint8_t>(
                static_cast<unsigned char>(character));
            auto found = nodes_[state].next.find(byte);
            if (found == nodes_[state].next.end()) {
                const std::uint32_t next =
                    static_cast<std::uint32_t>(nodes_.size());
                nodes_.emplace_back();
                nodes_[state].next.emplace(byte, next);
                state = next;
            } else {
                state = found->second;
            }
        }
        nodes_[state].accept |= access;
    }

    aaudit::Hfa build() const {
        aaudit::Hfa hfa;
        hfa.num_states = static_cast<std::uint32_t>(nodes_.size());
        hfa.num_trans = hfa.num_states * 256U;
        hfa.accept.assign(hfa.num_states, 0U);
        hfa.base.assign(hfa.num_states, 0U);
        hfa.chk.assign(hfa.num_trans, 0U);
        hfa.def.assign(hfa.num_states, 0U);
        hfa.nxt.assign(hfa.num_trans, 0U);
        for (std::size_t i = 0; i < hfa.ec.size(); ++i) {
            hfa.ec[i] = static_cast<std::uint8_t>(i);
        }

        for (std::uint32_t state = 0; state < hfa.num_states; ++state) {
            hfa.accept[state] = nodes_[state].accept;
            hfa.base[state] = state * 256U;
            for (std::uint32_t byte = 0; byte < 256U; ++byte) {
                const std::uint32_t index = (state * 256U) + byte;
                const auto found =
                    nodes_[state].next.find(static_cast<std::uint8_t>(byte));
                if (found == nodes_[state].next.end()) {
                    hfa.chk[index] =
                        hfa.num_states > 1U ? (state + 1U) % hfa.num_states : 0U;
                    hfa.nxt[index] = 0U;
                } else {
                    hfa.chk[index] = state;
                    hfa.nxt[index] = found->second;
                }
            }
        }
        return hfa;
    }

private:
    struct Node {
        std::map<std::uint8_t, std::uint32_t> next;
        std::uint32_t accept = 0;
    };

    std::vector<Node> nodes_;
};

aaudit::HfaTable make_table(aaudit::HfaTableId id, std::uint16_t flags,
                            aaudit::ElementWidth width,
                            const std::vector<std::uint32_t>& elements) {
    aaudit::HfaTable table;
    table.id = id;
    table.raw_id = static_cast<std::uint16_t>(id);
    table.flags = flags;
    table.width = width;
    table.high_count = 0U;
    table.low_count = static_cast<std::uint32_t>(elements.size());
    table.elements = elements;
    return table;
}

aaudit::HfaTableSet to_table_set(const aaudit::Hfa& hfa) {
    aaudit::HfaTableSet set;
    set.header_size = 16U;
    set.stream_size = 0U;
    set.flags = 0U;
    set.version = "1";
    set.tables[0] = make_table(aaudit::HfaTableId::Accept, aaudit::YYTD_DATA16,
                               aaudit::ElementWidth::U16, hfa.accept);
    set.tables[1] = make_table(aaudit::HfaTableId::Base, aaudit::YYTD_DATA32,
                               aaudit::ElementWidth::U32, hfa.base);
    set.tables[2] = make_table(aaudit::HfaTableId::Chk, aaudit::YYTD_DATA32,
                               aaudit::ElementWidth::U32, hfa.chk);
    set.tables[3] = make_table(aaudit::HfaTableId::Def, aaudit::YYTD_DATA16,
                               aaudit::ElementWidth::U16, hfa.def);
    set.tables[4] = make_table(aaudit::HfaTableId::Nxt, aaudit::YYTD_DATA32,
                               aaudit::ElementWidth::U32, hfa.nxt);
    set.tables[5] = make_table(aaudit::HfaTableId::Ec, aaudit::YYTD_DATA8,
                               aaudit::ElementWidth::U8, {});
    set.tables[5]->elements.reserve(256U);
    for (std::uint8_t value : hfa.ec) {
        set.tables[5]->elements.push_back(value);
    }
    set.tables[5]->low_count = 256U;
    if (hfa.has_accept2) {
        set.tables[6] =
            make_table(aaudit::HfaTableId::Accept2, aaudit::YYTD_DATA16,
                       aaudit::ElementWidth::U16, hfa.accept2);
    }
    return set;
}

std::vector<std::uint8_t> serialize_table_set(const aaudit::HfaTableSet& set) {
    std::vector<std::uint8_t> bytes(16U, 0U);
    write_u32_at(bytes, 0U, aaudit::kYythMagic);
    write_u32_at(bytes, 4U, 16U);
    bytes[14] = static_cast<std::uint8_t>('1');
    bytes[15] = 0U;

    for (const auto& table_option : set.tables) {
        if (!table_option.has_value()) {
            continue;
        }
        const aaudit::HfaTable& table = table_option.value();
        write_u16(bytes, table.raw_id);
        write_u16(bytes, table.flags);
        write_u32(bytes, table.high_count);
        write_u32(bytes, table.low_count);
        for (std::uint32_t element : table.elements) {
            if (table.width == aaudit::ElementWidth::U8) {
                bytes.push_back(static_cast<std::uint8_t>(element & 0xFFU));
            } else if (table.width == aaudit::ElementWidth::U16) {
                write_u16(bytes, static_cast<std::uint16_t>(element & 0xFFFFU));
            } else {
                write_u32(bytes, element);
            }
        }
        pad_to_eight(bytes);
    }
    write_u32_at(bytes, 8U, static_cast<std::uint32_t>(bytes.size()));
    return bytes;
}

std::vector<std::uint8_t> serialize_hfa(const aaudit::Hfa& hfa) {
    return serialize_table_set(to_table_set(hfa));
}

std::vector<std::uint8_t> wrap_profile(ByteView hfa_blob) {
    aaudit::UnpackWriter writer;
    writer.begin_struct("profile");
    writer.u32("version", 1U);
    writer.blob("hfa", hfa_blob);
    writer.string("name", "fixture");
    writer.end_struct();
    return writer.bytes();
}

aaudit::Hfa benign_hfa() {
    Trie trie;
    trie.add("/usr/bin/app", aaudit::AA_MAY_READ | aaudit::AA_MAY_EXEC);
    trie.add("/etc/passwd", aaudit::AA_MAY_READ);
    trie.add("/etc/shadow", aaudit::AA_MAY_READ);
    trie.add("/proc/sys/kernel/random/uuid", aaudit::AA_MAY_READ);
    trie.add("/tmp/workfile", aaudit::AA_MAY_READ | aaudit::AA_MAY_WRITE);
    trie.add("/dev/shm/data", aaudit::AA_MAY_READ | aaudit::AA_MAY_WRITE);
    return trie.build();
}

void test_unpack_roundtrip() {
    const std::vector<std::uint8_t> blob{0xDEU, 0xADU, 0xBEU, 0xEFU};
    aaudit::UnpackWriter writer;
    writer.begin_struct("policy");
    writer.u8("u8", 0x12U);
    writer.u16("u16", 0x3456U);
    writer.u32("u32", 0x789ABCDEU);
    writer.u64("u64", 0x0123456789ABCDEFULL);
    writer.string("text", "hello");
    writer.blob("raw", ByteView(blob));
    writer.begin_list("items");
    writer.u8("", 7U);
    writer.end_list();
    writer.end_struct();

    aaudit::UnpackedDocument document;
    const aaudit::Status status =
        aaudit::unpack(ByteView(writer.bytes()), aaudit::UnpackOptions{},
                       document);
    EXPECT(status.ok());
    EXPECT(document.values.size() == 1U);
    if (document.values.size() != 1U) {
        return;
    }
    const aaudit::UnpackedValue& policy = document.values.front();
    EXPECT(policy.tag == aaudit::Tag::Struct);
    EXPECT(policy.name == "policy");
    EXPECT(policy.children.size() == 7U);
    if (policy.children.size() != 7U) {
        return;
    }
    EXPECT(policy.children[0].scalar == 0x12U);
    EXPECT(policy.children[1].scalar == 0x3456U);
    EXPECT(policy.children[2].scalar == 0x789ABCDEU);
    EXPECT(policy.children[3].scalar == 0x0123456789ABCDEFULL);
    EXPECT(policy.children[4].text == "hello");
    EXPECT(policy.children[5].blob == blob);
    EXPECT(policy.children[6].tag == aaudit::Tag::List);
    EXPECT(policy.children[6].children.size() == 1U);
}

void test_unpack_rejects_malformed_streams() {
    aaudit::UnpackWriter writer;
    writer.begin_struct("profile");
    writer.u32("version", 1U);
    writer.blob("hfa", ByteView(std::vector<std::uint8_t>{1U, 2U, 3U}));
    writer.end_struct();
    std::vector<std::uint8_t> truncated = writer.bytes();
    truncated.pop_back();

    aaudit::UnpackedDocument document;
    EXPECT_STATUS(
        aaudit::unpack(ByteView(truncated), aaudit::UnpackOptions{}, document),
        aaudit::ErrorCode::Truncated);

    const std::vector<std::uint8_t> illegal{0xFFU};
    EXPECT_STATUS(
        aaudit::unpack(ByteView(illegal), aaudit::UnpackOptions{}, document),
        aaudit::ErrorCode::IllegalTag);

    const std::vector<std::uint8_t> unmatched{
        static_cast<std::uint8_t>(aaudit::Tag::StructEnd)};
    EXPECT_STATUS(
        aaudit::unpack(ByteView(unmatched), aaudit::UnpackOptions{}, document),
        aaudit::ErrorCode::UnmatchedEndTag);

    aaudit::UnpackWriter deep;
    deep.begin_list("a").begin_list("b").begin_list("c").end_list().end_list().end_list();
    aaudit::UnpackOptions shallow;
    shallow.max_depth = 2U;
    EXPECT_STATUS(
        aaudit::unpack(ByteView(deep.bytes()), shallow, document),
        aaudit::ErrorCode::DepthLimitExceeded);
}

void test_hfa_table_parsing_and_magic() {
    const aaudit::Hfa hfa = benign_hfa();
    const std::vector<std::uint8_t> blob = serialize_hfa(hfa);

    aaudit::HfaTableSet set;
    const aaudit::Status parse_status = aaudit::parse_hfa_table_set(
        ByteView(blob), aaudit::HfaParseOptions{}, set);
    if (!parse_status.ok()) {
        std::cerr << "HFA parse failed: "
                  << aaudit::error_code_name(parse_status.error().code) << " at "
                  << parse_status.error().offset << ": "
                  << parse_status.error().message << "\n";
        std::cerr << "states=" << hfa.num_states << " trans=" << hfa.num_trans
                  << " blob=" << blob.size() << "\n";
        for (const auto& table_option : set.tables) {
            if (table_option.has_value()) {
                const aaudit::HfaTable& table = table_option.value();
                std::cerr << "table id=" << table.raw_id
                          << " width="
                          << static_cast<unsigned>(table.width)
                          << " count=" << table.elements.size() << "\n";
            }
        }
    }
    EXPECT(parse_status.ok());
    if (!parse_status.ok()) {
        return;
    }
    EXPECT(set.version == "1");
    EXPECT(set.table(aaudit::HfaTableId::Base) != nullptr);
    EXPECT(set.table(aaudit::HfaTableId::Base)->width ==
           aaudit::ElementWidth::U32);
    EXPECT(set.table(aaudit::HfaTableId::Accept)->width ==
           aaudit::ElementWidth::U16);
    EXPECT(set.table(aaudit::HfaTableId::Ec)->width ==
           aaudit::ElementWidth::U8);

    aaudit::Hfa parsed;
    EXPECT(aaudit::parse_hfa(ByteView(blob), aaudit::HfaParseOptions{},
                             aaudit::HfaValidationOptions{}, parsed)
               .ok());
    EXPECT(parsed.num_states == hfa.num_states);

    std::vector<std::uint8_t> bad_magic = blob;
    bad_magic[0] = 0U;
    EXPECT_STATUS(
        aaudit::parse_hfa(ByteView(bad_magic), aaudit::HfaParseOptions{},
                          aaudit::HfaValidationOptions{}, parsed),
        aaudit::ErrorCode::HfaBadMagic);

    std::vector<std::uint8_t> bad_size = blob;
    write_u32_at(bad_size, 8U, static_cast<std::uint32_t>(bad_size.size() - 8U));
    EXPECT_STATUS(
        aaudit::parse_hfa(ByteView(bad_size), aaudit::HfaParseOptions{},
                          aaudit::HfaValidationOptions{}, parsed),
        aaudit::ErrorCode::HfaSizeMismatch);

    std::vector<std::uint8_t> bad_width = blob;
    write_u16_at(bad_width, 16U + 2U, 0x7777U);
    EXPECT_STATUS(
        aaudit::parse_hfa(ByteView(bad_width), aaudit::HfaParseOptions{},
                          aaudit::HfaValidationOptions{}, parsed),
        aaudit::ErrorCode::HfaUnsupportedWidth);
}

void test_hfa_transition_and_default_validation() {
    const aaudit::Hfa hfa = benign_hfa();
    aaudit::HfaTableSet set = to_table_set(hfa);

    aaudit::Hfa validated;
    EXPECT(aaudit::validate_hfa_table_set(set, aaudit::HfaValidationOptions{},
                                          validated)
               .ok());

    aaudit::HfaTableSet cycle = set;
    cycle.tables[3]->elements[1] = 2U;
    cycle.tables[3]->elements[2] = 1U;
    EXPECT_STATUS(
        aaudit::validate_hfa_table_set(cycle, aaudit::HfaValidationOptions{},
                                       validated),
        aaudit::ErrorCode::HfaDefCycle);

    aaudit::HfaTableSet def_range = set;
    def_range.tables[3]->elements[1] = validated.num_states;
    EXPECT_STATUS(
        aaudit::validate_hfa_table_set(def_range, aaudit::HfaValidationOptions{},
                                       validated),
        aaudit::ErrorCode::HfaDefOutOfRange);

    aaudit::HfaTableSet overflow = set;
    overflow.tables[1]->elements[0] = 0xFFFFFFFFU;
    EXPECT_STATUS(
        aaudit::validate_hfa_table_set(overflow, aaudit::HfaValidationOptions{},
                                       validated),
        aaudit::ErrorCode::HfaTransitionOverflow);

    aaudit::HfaTableSet out_of_range = set;
    out_of_range.tables[1]->elements[0] = validated.num_trans;
    EXPECT_STATUS(
        aaudit::validate_hfa_table_set(out_of_range,
                                       aaudit::HfaValidationOptions{},
                                       validated),
        aaudit::ErrorCode::HfaTransitionOutOfRange);

    aaudit::HfaTableSet bad_next = set;
    bad_next.tables[4]->elements[47] = validated.num_states;
    EXPECT_STATUS(
        aaudit::validate_hfa_table_set(bad_next, aaudit::HfaValidationOptions{},
                                       validated),
        aaudit::ErrorCode::HfaNextOutOfRange);

    aaudit::HfaTableSet reserved = set;
    reserved.tables[0]->elements[0] = 0x00010000U;
    EXPECT_STATUS(
        aaudit::validate_hfa_table_set(reserved, aaudit::HfaValidationOptions{},
                                       validated),
        aaudit::ErrorCode::HfaReservedPermissionBit);

    aaudit::HfaTableSet bad_ec = set;
    bad_ec.tables[5]->width = aaudit::ElementWidth::U16;
    EXPECT_STATUS(
        aaudit::validate_hfa_table_set(bad_ec, aaudit::HfaValidationOptions{},
                                       validated),
        aaudit::ErrorCode::HfaEcInvalid);
}

void test_hfa_u8_tables() {
    aaudit::HfaTableSet set;
    set.header_size = 16U;
    set.version = "1";
    set.tables[0] = make_table(aaudit::HfaTableId::Accept, aaudit::YYTD_DATA8,
                               aaudit::ElementWidth::U8, {0U, aaudit::AA_MAY_READ});
    set.tables[1] = make_table(aaudit::HfaTableId::Base, aaudit::YYTD_DATA8,
                               aaudit::ElementWidth::U8, {0U, 2U});
    set.tables[2] = make_table(aaudit::HfaTableId::Chk, aaudit::YYTD_DATA8,
                               aaudit::ElementWidth::U8, {0U, 1U, 1U, 0U});
    set.tables[3] = make_table(aaudit::HfaTableId::Def, aaudit::YYTD_DATA8,
                               aaudit::ElementWidth::U8, {0U, 0U});
    set.tables[4] = make_table(aaudit::HfaTableId::Nxt, aaudit::YYTD_DATA8,
                               aaudit::ElementWidth::U8, {1U, 0U, 1U, 0U});
    std::vector<std::uint32_t> classes(256U, 0U);
    classes[0] = 1U;
    set.tables[5] = make_table(aaudit::HfaTableId::Ec, aaudit::YYTD_DATA8,
                               aaudit::ElementWidth::U8, classes);

    const std::vector<std::uint8_t> blob = serialize_table_set(set);
    aaudit::Hfa parsed;
    const aaudit::Status status =
        aaudit::parse_hfa(ByteView(blob), aaudit::HfaParseOptions{},
                          aaudit::HfaValidationOptions{}, parsed);
    EXPECT(status.ok());
    if (status.ok()) {
        EXPECT(parsed.num_states == 2U);
        EXPECT(parsed.num_trans == 4U);
        EXPECT(parsed.transition(0U, static_cast<std::uint8_t>('a')) == 1U);
    }
}

void test_profile_audit_accepts_benign_policy() {
    const std::vector<std::uint8_t> blob = serialize_hfa(benign_hfa());
    const std::vector<std::uint8_t> profile = wrap_profile(ByteView(blob));

    aaudit::ProfileAuditReport report;
    const aaudit::Status status = aaudit::audit_profile(
        ByteView(profile), aaudit::ProfileAuditOptions{}, report);
    EXPECT(status.ok());
    EXPECT(report.hfas.size() == 1U);
    EXPECT(report.ok());
    if (!report.ok()) {
        for (const aaudit::Finding& finding : report.audit.findings) {
            std::cerr << "unexpected finding: " << finding.code << " "
                      << finding.path << " access=" << finding.access << "\n";
        }
    }
}

void test_truncated_profile_and_bad_embedded_magic() {
    const std::vector<std::uint8_t> blob = serialize_hfa(benign_hfa());
    std::vector<std::uint8_t> profile = wrap_profile(ByteView(blob));
    profile.pop_back();

    aaudit::ProfileAuditReport report;
    EXPECT_STATUS(
        aaudit::audit_profile(ByteView(profile),
                              aaudit::ProfileAuditOptions{}, report),
        aaudit::ErrorCode::Truncated);

    std::vector<std::uint8_t> bad_blob = blob;
    bad_blob[0] = 0U;
    const std::vector<std::uint8_t> bad_profile =
        wrap_profile(ByteView(bad_blob));
    EXPECT_STATUS(
        aaudit::audit_profile(ByteView(bad_profile),
                              aaudit::ProfileAuditOptions{}, report),
        aaudit::ErrorCode::HfaBadMagic);
}

void test_sensitive_path_variants() {
    Trie slash_trie;
    slash_trie.add("/etc/shadow", aaudit::AA_MAY_READ);
    slash_trie.add("/etc//shadow", aaudit::AA_MAY_WRITE);
    const aaudit::AuditReport slash_report = aaudit::audit_hfa(
        slash_trie.build(), aaudit::default_security_baseline());
    EXPECT(!slash_report.ok());
    EXPECT(std::any_of(slash_report.findings.begin(), slash_report.findings.end(),
                       [](const aaudit::Finding& finding) {
                           return finding.code == "sensitive_path.write" &&
                                  finding.path == "/etc//shadow";
                       }));

    Trie dot_trie;
    dot_trie.add("/etc/shadow", aaudit::AA_MAY_READ);
    dot_trie.add("/etc/./shadow", aaudit::AA_MAY_WRITE);
    const aaudit::AuditReport dot_report = aaudit::audit_hfa(
        dot_trie.build(), aaudit::default_security_baseline());
    EXPECT(!dot_report.ok());
    EXPECT(std::any_of(dot_report.findings.begin(), dot_report.findings.end(),
                       [](const aaudit::Finding& finding) {
                           return finding.code == "sensitive_path.write" &&
                                  finding.path == "/etc/./shadow";
                       }));

    std::string nul_path = "/etc/shadow";
    nul_path.push_back('\0');
    nul_path += "/payload";
    Trie nul_trie;
    nul_trie.add("/etc/shadow", aaudit::AA_MAY_READ);
    nul_trie.add(nul_path, aaudit::AA_MAY_WRITE);
    const aaudit::Hfa nul_hfa = nul_trie.build();
    const aaudit::AuditReport nul_report = aaudit::audit_hfa(
        nul_hfa, aaudit::default_security_baseline());
    EXPECT(!nul_report.ok());
    EXPECT(std::any_of(nul_report.findings.begin(), nul_report.findings.end(),
                       [](const aaudit::Finding& finding) {
                           return finding.code == "sensitive_path.write" ||
                                  finding.code == "sensitive_path.nul_write";
                       }));
}

void test_tmp_write_exec_and_ux() {
    Trie write_exec;
    write_exec.add("/tmp/payload",
                   aaudit::AA_MAY_WRITE | aaudit::AA_MAY_EXEC);
    const aaudit::AuditReport write_exec_report = aaudit::audit_hfa(
        write_exec.build(), aaudit::default_security_baseline());
    EXPECT(!write_exec_report.ok());
    EXPECT(std::any_of(
        write_exec_report.findings.begin(), write_exec_report.findings.end(),
        [](const aaudit::Finding& finding) {
            return finding.code == "writable_dir.reachable_write_exec" &&
                   (finding.path == "/tmp" || finding.path == "/tmp/");
        }));

    Trie ux;
    ux.add("/tmp/ux", aaudit::AA_MAY_WRITE | aaudit::AA_EXEC_UX);
    const aaudit::AuditReport ux_report = aaudit::audit_hfa(
        ux.build(), aaudit::default_security_baseline());
    EXPECT(!ux_report.ok());
    EXPECT(std::any_of(ux_report.findings.begin(), ux_report.findings.end(),
                       [](const aaudit::Finding& finding) {
                           return finding.code == "writable_dir.reachable_ux";
                       }));
}

void test_profile_audit_blocks_malicious_hfa() {
    Trie trie;
    trie.add("/etc//shadow", aaudit::AA_MAY_WRITE);
    trie.add("/tmp/payload",
             aaudit::AA_MAY_WRITE | aaudit::AA_MAY_EXEC);
    const std::vector<std::uint8_t> blob = serialize_hfa(trie.build());
    const std::vector<std::uint8_t> profile = wrap_profile(ByteView(blob));

    aaudit::ProfileAuditReport report;
    EXPECT_STATUS(
        aaudit::audit_profile(ByteView(profile),
                              aaudit::ProfileAuditOptions{}, report),
        aaudit::ErrorCode::AuditViolation);
    EXPECT(!report.ok());
    EXPECT(!report.audit.findings.empty());
}

}  // namespace

int main() {
    test_unpack_roundtrip();
    test_unpack_rejects_malformed_streams();
    test_hfa_table_parsing_and_magic();
    test_hfa_transition_and_default_validation();
    test_hfa_u8_tables();
    test_profile_audit_accepts_benign_policy();
    test_truncated_profile_and_bad_embedded_magic();
    test_sensitive_path_variants();
    test_tmp_write_exec_and_ux();
    test_profile_audit_blocks_malicious_hfa();

    if (g_failures != 0) {
        std::cerr << g_failures << " test expectation(s) failed\n";
        return 1;
    }
    std::cout << "all aaudit tests passed\n";
    return 0;
}

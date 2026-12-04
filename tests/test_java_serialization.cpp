#include "gsb/java_serialization.hpp"
#include "stream_builder.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace gsb::jser;
using namespace gsb::jser::test;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                          \
        ++g_check_count;                                                                          \
        if (!(condition)) {                                                                       \
            ++g_failure_count;                                                                    \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ":" << __LINE__   \
                      << '\n';                                                                     \
        }                                                                                         \
    } while (false)

bool has_code(const AuditReport& report, FindingCode code) {
    return report.has_code(code);
}

void test_legal_simple_stream_is_allowed() {
    StreamBuilder builder;
    builder.magic();
    builder.tag(TC_OBJECT);
    builder.write_class_desc("com.example.Legal", 0x1020304050607080ULL, SC_SERIALIZABLE,
                             {FieldSpec{'I', "answer", ""}});
    builder.u32(42);

    AuditReport report = audit_builder(builder);
    CHECK(report.parsed);
    CHECK(report.verdict == Verdict::Allow);
    CHECK(report.findings.empty());
    CHECK(report.stats.objects == 1);
    CHECK(report.stats.class_descriptors == 1);
    CHECK(report.stats.handles_assigned == 2);
}

void test_legal_string_field_and_primitive_array() {
    {
        StreamBuilder builder;
        FieldSpec name_field{'L', "name", "java/lang/String"};
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.write_class_desc("com.example.Person", 0x1111222233334444ULL,
                                 SC_SERIALIZABLE, {name_field});
        builder.tag(TC_STRING).utf("Alice");

        AuditReport report = audit_builder(builder);
        CHECK(report.parsed);
        CHECK(report.verdict == Verdict::Allow);
        CHECK(report.findings.empty());
        CHECK(report.stats.objects == 1);
        CHECK(report.stats.strings == 2);
    }

    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_ARRAY);
        builder.write_class_desc("[I", 0x2222333344445555ULL, SC_SERIALIZABLE);
        builder.u32(3).u32(1).u32(2).u32(3);

        AuditReport report = audit_builder(builder);
        CHECK(report.parsed);
        CHECK(report.verdict == Verdict::Allow);
        CHECK(report.stats.arrays == 1);
        CHECK(report.stats.max_array_length_seen == 3);
    }
}

void test_legal_custom_blocks_and_all_control_codes() {
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.write_class_desc("com.example.CustomWriter", 0x3333444455556666ULL,
                                 SC_SERIALIZABLE | SC_WRITE_METHOD);
        builder.tag(TC_BLOCKDATA).u8(3).raw(std::string("ABC"));
        builder.tag(TC_BLOCKDATALONG).u32(2).raw(std::string("DE"));
        builder.tag(TC_STRING).utf("inside-block");
        builder.tag(TC_ENDBLOCKDATA);

        AuditReport report = audit_builder(builder);
        CHECK(report.parsed);
        CHECK(report.verdict == Verdict::Allow);
        CHECK(report.findings.empty());
    }

    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_STRING).utf("short-string");
        builder.tag(TC_LONGSTRING).long_utf("long-string");
        builder.tag(TC_CLASS);
        builder.write_class_desc("java.lang.String", 0x4444555566667777ULL, SC_SERIALIZABLE);
        builder.tag(TC_EXCEPTION);
        builder.tag(TC_NULL);

        AuditReport report = audit_builder(builder);
        CHECK(report.parsed);
        CHECK(report.verdict == Verdict::Allow);
        CHECK(report.stats.strings == 2);
        CHECK(report.stats.class_values == 1);
    }
}

void test_legal_class_descriptor_reference() {
    StreamBuilder builder;
    builder.magic();
    builder.tag(TC_OBJECT);
    builder.write_class_desc("com.example.SharedClass", 0x5555666677778888ULL,
                             SC_SERIALIZABLE, {FieldSpec{'I', "value", ""}});
    builder.u32(1);

    builder.tag(TC_OBJECT);
    builder.tag(TC_REFERENCE).u32(BASE_WIRE_HANDLE);
    builder.u32(2);

    AuditReport report = audit_builder(builder);
    CHECK(report.parsed);
    CHECK(report.verdict == Verdict::Allow);
    CHECK(report.findings.empty());
    CHECK(report.stats.class_descriptors == 1);
    CHECK(report.stats.objects == 2);
}

void test_gadget_class_uid_proxy_and_whitelist() {
    AuditConfig config;
    config.gadget_class_names = {"com.evil.Gadget", "org.evil.*Chain"};
    config.gadget_serial_uids = {"0x0123456789ABCDEF"};
    config.gadget_proxy_interfaces = {"com.evil.ProxyInterface"};

    StreamBuilder gadget;
    gadget.magic();
    gadget.tag(TC_OBJECT);
    gadget.write_class_desc("com.evil.Gadget", 0x0123456789ABCDEFULL, SC_SERIALIZABLE);
    AuditReport report = audit_builder(gadget, config);
    CHECK(has_code(report, FindingCode::GadgetClassName));
    CHECK(has_code(report, FindingCode::GadgetSerialUid));
    CHECK(report.blocked());

    StreamBuilder proxy;
    proxy.magic();
    proxy.tag(TC_OBJECT);
    proxy.write_proxy_desc({"com.evil.ProxyInterface", "com.example.GoodInterface"});
    AuditReport proxy_report = audit_builder(proxy, config);
    CHECK(has_code(proxy_report, FindingCode::GadgetProxyInterface));
    CHECK(proxy_report.stats.proxy_descriptors == 1);
    CHECK(proxy_report.blocked());

    AuditConfig whitelist;
    whitelist.enforce_whitelist = true;
    whitelist.allowed_class_prefixes = {"com.example."};

    StreamBuilder allowed;
    allowed.magic();
    allowed.tag(TC_OBJECT);
    allowed.write_class_desc("com.example.Legal", 0x6666777788889999ULL, SC_SERIALIZABLE);
    AuditReport allowed_report = audit_builder(allowed, whitelist);
    CHECK(allowed_report.verdict == Verdict::Allow);

    StreamBuilder denied;
    denied.magic();
    denied.tag(TC_OBJECT);
    denied.write_class_desc("com.evil.Hidden", 0x7777888899990000ULL, SC_SERIALIZABLE);
    AuditReport denied_report = audit_builder(denied, whitelist);
    CHECK(has_code(denied_report, FindingCode::ClassNotWhitelisted));
    CHECK(denied_report.blocked());
}

void test_protocol_framing_errors() {
    {
        const std::vector<std::uint8_t> bad_magic = {0xCA, 0xFE, 0xBA, 0xBE, 0x00, 0x05};
        AuditReport report = audit_stream(bad_magic);
        CHECK(!report.parsed);
        CHECK(has_code(report, FindingCode::InvalidMagic));
        CHECK(report.findings.front().offset == 0);
        CHECK(report.blocked());
    }
    {
        StreamBuilder builder;
        builder.u16(STREAM_MAGIC).u16(0x0004);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::InvalidVersion));
        CHECK(report.findings.front().offset == 2);
    }
    {
        StreamBuilder builder;
        builder.magic().u8(0x2F);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::InvalidTypeCode));
        CHECK(report.findings.front().offset == 4);
    }
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.write_class_desc("Legal", 0x8888999900001111ULL, SC_SERIALIZABLE);
        builder.u32(1);
        const std::vector<std::uint8_t> full = builder.bytes();
        const std::vector<std::uint8_t> truncated(full.begin(), full.begin() + 12);
        AuditReport report = audit_stream(truncated);
        CHECK(!report.parsed);
        CHECK(has_code(report, FindingCode::TruncatedStream));
    }
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.write_class_desc("OpenBlock", 0x9999000011112222ULL,
                                 SC_SERIALIZABLE | SC_WRITE_METHOD);
        builder.tag(TC_BLOCKDATA).u8(1).u8(0x00);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::UnclosedBlock));
        CHECK(report.blocked());
    }
    {
        StreamBuilder builder;
        builder.magic().tag(TC_ENDBLOCKDATA);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::UnexpectedEndBlock));
    }
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.write_class_desc("Trailing", 0xAAAABBBBCCCCDDDDULL, SC_SERIALIZABLE);
        const std::size_t valid_size = builder.size();
        std::vector<std::uint8_t> bytes = builder.take();
        bytes.push_back(0xDE);
        AuditReport report = audit_stream(bytes);
        CHECK(has_code(report, FindingCode::TrailingBytes));
        CHECK(has_code(report, FindingCode::InvalidTypeCode));
        bool trailing_offset_reported = false;
        for (const Finding& finding : report.findings) {
            if (finding.code == FindingCode::TrailingBytes && finding.offset == valid_size) {
                trailing_offset_reported = true;
            }
        }
        CHECK(trailing_offset_reported);
    }
}

void test_handle_reference_errors_and_type_misuse() {
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_REFERENCE).u32(0x00000001U);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::ReferenceOutOfRange));
        CHECK(report.findings.front().offset == 4);
        CHECK(report.blocked());
    }
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_REFERENCE).u32(BASE_WIRE_HANDLE + 5U);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::ForwardReference));
        CHECK(report.blocked());
    }
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_STRING).utf("prior-string");
        builder.tag(TC_OBJECT);
        builder.tag(TC_REFERENCE).u32(BASE_WIRE_HANDLE);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::HandleTypeMismatch));
        CHECK(report.blocked());
    }
}

void test_class_and_object_cycles() {
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.tag(TC_CLASSDESC);
        builder.utf("com.example.CyclicSuper");
        builder.u64(0xAAAA1111BBBB2222ULL);
        builder.u8(SC_SERIALIZABLE);
        builder.u16(0);
        builder.tag(TC_ENDBLOCKDATA);
        builder.tag(TC_REFERENCE).u32(BASE_WIRE_HANDLE);

        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::ClassCycle));
        CHECK(report.blocked());
    }
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.tag(TC_CLASSDESC);
        builder.utf("com.example.CyclicObject");
        builder.u64(0xBBBB2222CCCC3333ULL);
        builder.u8(SC_SERIALIZABLE);
        builder.u16(1);
        builder.u8('L');
        builder.utf("self");
        builder.tag(TC_STRING).utf("java/lang/Object");
        builder.tag(TC_ENDBLOCKDATA);
        builder.tag(TC_NULL);
        builder.tag(TC_REFERENCE).u32(BASE_WIRE_HANDLE + 2U);

        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::ObjectCycle));
        CHECK(report.blocked());
    }
}

void test_dag_amplification_and_array_redline() {
    {
        StreamBuilder builder;
        builder.magic();

        builder.tag(TC_ARRAY);
        builder.write_class_desc("[I", 0xCCCC3333DDDD4444ULL, SC_SERIALIZABLE);
        const std::uint32_t leaf_array_handle = BASE_WIRE_HANDLE + 1U;
        builder.u32(1).u32(0);

        std::uint32_t child_handle = leaf_array_handle;
        constexpr int layer_count = 8;
        constexpr std::uint32_t fanout = 3;
        for (int layer = 1; layer <= layer_count; ++layer) {
            builder.tag(TC_ARRAY);
            builder.write_class_desc("[Ljava/lang/Object;",
                                     0xDDDD444400000000ULL + static_cast<std::uint64_t>(layer),
                                     SC_SERIALIZABLE);
            const std::uint32_t parent_array_handle =
                BASE_WIRE_HANDLE + 1U + static_cast<std::uint32_t>(layer * 2);
            builder.u32(fanout);
            for (std::uint32_t element = 0; element < fanout; ++element) {
                builder.tag(TC_REFERENCE).u32(child_handle);
            }
            child_handle = parent_array_handle;
        }

        AuditConfig config;
        config.max_nodes = 10000;
        config.max_recursion_depth = 64;
        config.max_array_length = 1024;
        config.max_dag_unfolded_occurrences = 500;
        config.max_dag_amplification_ratio = 2.0;

        AuditReport report = audit_builder(builder, config);
        CHECK(report.parsed);
        CHECK(has_code(report, FindingCode::DagAmplification));
        CHECK(report.stats.dag_unfolded_occurrences >= config.max_dag_unfolded_occurrences);
        CHECK(report.stats.dag_amplification_ratio > config.max_dag_amplification_ratio);
        CHECK(report.blocked());
    }
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_ARRAY);
        builder.write_class_desc("[I", 0xDDDD5555EEEE6666ULL, SC_SERIALIZABLE);
        builder.u32(1000);
        for (int i = 0; i < 1000; ++i) {
            builder.u32(static_cast<std::uint32_t>(i));
        }

        AuditConfig config;
        config.max_array_length = 100;
        AuditReport report = audit_builder(builder, config);
        CHECK(report.parsed);
        CHECK(has_code(report, FindingCode::ArrayLengthRedline));
        CHECK(report.stats.max_array_length_seen == 1000);
        CHECK(report.blocked());
    }
}

void test_flag_confusion_enum_and_duplicate_fields() {
    {
        StreamBuilder builder;
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.write_class_desc("com.example.FlagConflict", 0xEEEE6666FFFF7777ULL,
                                 SC_SERIALIZABLE | SC_EXTERNALIZABLE);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::FlagsConflict));
        CHECK(report.blocked());
    }
    {
        StreamBuilder good_enum;
        good_enum.magic();
        good_enum.tag(TC_ENUM);
        good_enum.write_class_desc("com.example.GoodEnum", 0xFFFF777788880000ULL,
                                   SC_ENUM | SC_SERIALIZABLE);
        good_enum.utf("VALUE");
        AuditReport good_report = audit_builder(good_enum);
        CHECK(good_report.parsed);
        CHECK(good_report.verdict == Verdict::Allow);
        CHECK(good_report.stats.enums == 1);
    }
    {
        StreamBuilder bad_enum;
        bad_enum.magic();
        bad_enum.tag(TC_ENUM);
        bad_enum.tag(TC_CLASSDESC);
        bad_enum.utf("com.example.BadEnum");
        bad_enum.u64(0x0000888899991111ULL);
        bad_enum.u8(SC_ENUM | SC_SERIALIZABLE);
        bad_enum.u16(1);
        bad_enum.u8('I').utf("nonZeroField");
        bad_enum.tag(TC_ENDBLOCKDATA);
        bad_enum.tag(TC_NULL);
        bad_enum.utf("ONE");
        AuditReport report = audit_builder(bad_enum);
        CHECK(has_code(report, FindingCode::EnumFieldsPresent));
        CHECK(report.blocked());
    }
    {
        StreamBuilder builder;
        FieldSpec duplicate{'I', "duplicate", ""};
        builder.magic();
        builder.tag(TC_OBJECT);
        builder.write_class_desc("com.example.DuplicateFields", 0x1111222233334444ULL,
                                 SC_SERIALIZABLE, {duplicate, duplicate});
        builder.u32(1).u32(2);
        AuditReport report = audit_builder(builder);
        CHECK(has_code(report, FindingCode::DuplicateFieldName));
        CHECK(report.verdict == Verdict::Review);
    }
}

void test_reset_detection_strict_policy_and_handle_reuse() {
    StreamBuilder reset_only;
    reset_only.magic();
    reset_only.tag(TC_RESET);
    reset_only.tag(TC_OBJECT);
    reset_only.write_class_desc("com.example.AfterReset", 0x2222333344445555ULL,
                               SC_SERIALIZABLE);

    AuditConfig audit_config;
    audit_config.reset_policy = ResetPolicy::Audit;
    AuditReport audit_report = audit_builder(reset_only, audit_config);
    CHECK(has_code(audit_report, FindingCode::ResetDetected));
    CHECK(audit_report.findings.front().offset == 4);
    CHECK(audit_report.verdict == Verdict::Review);
    CHECK(audit_report.stats.reset_count == 1);

    AuditConfig strict_config = audit_config;
    strict_config.reset_policy = ResetPolicy::Strict;
    AuditReport strict_report = audit_builder(reset_only, strict_config);
    CHECK(has_code(strict_report, FindingCode::ResetPolicyBlocked));
    CHECK(strict_report.blocked());

    AuditConfig ignore_config;
    ignore_config.reset_policy = ResetPolicy::Ignore;
    AuditReport ignore_report = audit_builder(reset_only, ignore_config);
    CHECK(!has_code(ignore_report, FindingCode::ResetDetected));
    CHECK(ignore_report.verdict == Verdict::Allow);

    StreamBuilder reuse;
    reuse.magic();
    reuse.tag(TC_OBJECT);
    reuse.write_class_desc("com.example.BeforeReset", 0x3333444455556666ULL,
                           SC_SERIALIZABLE);
    reuse.tag(TC_RESET);
    reuse.tag(TC_OBJECT);
    reuse.write_class_desc("com.example.ReusedHandle", 0x4444555566667777ULL,
                           SC_SERIALIZABLE);
    reuse.tag(TC_REFERENCE).u32(BASE_WIRE_HANDLE + 1U);

    AuditReport reuse_report = audit_builder(reuse, audit_config);
    CHECK(has_code(reuse_report, FindingCode::ResetDetected));
    CHECK(has_code(reuse_report, FindingCode::ResetHandleReuse));
    CHECK(reuse_report.stats.reset_count == 1);
}

void test_detector_modules_can_be_disabled() {
    StreamBuilder builder;
    builder.magic();
    builder.tag(TC_OBJECT);
    builder.write_class_desc("com.evil.Gadget", 0x5555666677778888ULL, SC_SERIALIZABLE);

    AuditConfig config;
    config.gadget_class_names = {"com.evil.Gadget"};
    config.enable_class_detection = false;
    AuditReport report = audit_builder(builder, config);
    CHECK(!has_code(report, FindingCode::GadgetClassName));
    CHECK(report.verdict == Verdict::Allow);
}

#define RUN_TEST(name)                                                                             \
    do {                                                                                           \
        std::cout << "[ RUN      ] " << #name << '\n';                                            \
        name();                                                                                    \
    } while (false)

} // namespace

int main() {
    RUN_TEST(test_legal_simple_stream_is_allowed);
    RUN_TEST(test_legal_string_field_and_primitive_array);
    RUN_TEST(test_legal_custom_blocks_and_all_control_codes);
    RUN_TEST(test_legal_class_descriptor_reference);
    RUN_TEST(test_gadget_class_uid_proxy_and_whitelist);
    RUN_TEST(test_protocol_framing_errors);
    RUN_TEST(test_handle_reference_errors_and_type_misuse);
    RUN_TEST(test_class_and_object_cycles);
    RUN_TEST(test_dag_amplification_and_array_redline);
    RUN_TEST(test_flag_confusion_enum_and_duplicate_fields);
    RUN_TEST(test_reset_detection_strict_policy_and_handle_reuse);
    RUN_TEST(test_detector_modules_can_be_disabled);

    std::cout << "\n" << g_check_count << " checks, " << g_failure_count << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}

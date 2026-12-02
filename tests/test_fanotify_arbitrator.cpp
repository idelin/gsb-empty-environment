#include "gsb/fanotify_arbitrator.hpp"

#include <cstdio>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace gsb::fanotify;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        throw std::runtime_error(std::string("CHECK failed: ") + expression + " at " +
                                 file + ":" + std::to_string(line));
    }
}

template <class Left, class Right>
void checkEqual(const Left& left, const Right& right, const char* expression,
                const char* file, int line) {
    ++g_checks;
    if (!(left == right)) {
        throw std::runtime_error(std::string("CHECK_EQ failed: ") + expression +
                                 " at " + file + ":" + std::to_string(line));
    }
}

#define CHECK(condition) checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(left, right) checkEqual((left), (right), #left " == " #right, __FILE__, __LINE__)

void putU16At(std::vector<byte_t>& buffer, std::size_t offset, u16 value) {
    buffer[offset] = static_cast<byte_t>(value & 0xffu);
    buffer[offset + 1] = static_cast<byte_t>((value >> 8) & 0xffu);
}

void putU32At(std::vector<byte_t>& buffer, std::size_t offset, u32 value) {
    for (int i = 0; i < 4; ++i) {
        buffer[offset + static_cast<std::size_t>(i)] =
            static_cast<byte_t>((value >> (8 * i)) & 0xffu);
    }
}

std::vector<byte_t> metadataBytes(
    u32 event_len, u8 version = FANOTIFY_METADATA_VERSION,
    u16 metadata_len = FANOTIFY_METADATA_WIRE_SIZE, u64 mask = FAN_OPEN_PERM,
    i32 fd = 11, i32 pid = 1000) {
    std::vector<byte_t> buffer;
    writeLe32(buffer, event_len);
    buffer.push_back(version);
    buffer.push_back(0);
    writeLe16(buffer, metadata_len);
    writeLe64(buffer, mask);
    writeLe32(buffer, static_cast<u32>(fd));
    writeLe32(buffer, static_cast<u32>(pid));
    return buffer;
}

std::vector<byte_t> makeFidRecord(
    u8 info_type, i32 fsid_first, i32 fsid_second, u32 handle_type,
    const std::vector<byte_t>& handle, const std::string& name = {},
    u32 declared_handle_bytes = 0, bool terminate_name = true) {
    std::vector<byte_t> record;
    record.push_back(info_type);
    record.push_back(0);
    const std::size_t length_offset = record.size();
    record.push_back(0);
    record.push_back(0);

    writeLe32(record, static_cast<u32>(fsid_first));
    writeLe32(record, static_cast<u32>(fsid_second));
    const u32 handle_bytes =
        declared_handle_bytes != 0 ? declared_handle_bytes
                                   : static_cast<u32>(handle.size());
    writeLe32(record, handle_bytes);
    writeLe32(record, handle_type);
    record.insert(record.end(), handle.begin(), handle.end());

    if (info_type == FAN_EVENT_INFO_TYPE_DFID_NAME) {
        record.insert(record.end(), name.begin(), name.end());
        if (terminate_name) {
            record.push_back(0);
        }
    }

    const u16 length = static_cast<u16>(record.size());
    putU16At(record, length_offset, length);
    return record;
}

std::vector<byte_t> makeEvent(
    u64 mask, i32 fd, i32 pid, const std::vector<byte_t>& extensions = {},
    u32 event_len_override = 0, u8 version = FANOTIFY_METADATA_VERSION,
    u16 metadata_len = FANOTIFY_METADATA_WIRE_SIZE) {
    std::vector<byte_t> event = metadataBytes(
        static_cast<u32>(FANOTIFY_METADATA_WIRE_SIZE + extensions.size()),
        version, metadata_len, mask, fd, pid);
    event.insert(event.end(), extensions.begin(), extensions.end());
    if (event_len_override != 0) {
        putU32At(event, 0, event_len_override);
    }
    return event;
}

std::vector<byte_t> concatenate(std::vector<byte_t> left,
                               const std::vector<byte_t>& right) {
    left.insert(left.end(), right.begin(), right.end());
    return left;
}

FileIdentity makeIdentity(u64 namespace_id, u64 mount_id, u64 fsid, u64 inode,
                         u64 generation = 1, std::string path = {}) {
    FileIdentity identity;
    identity.key = FileKey{namespace_id, mount_id, fsid, inode};
    identity.generation = generation;
    identity.path = std::move(path);
    return identity;
}

bool parseFirst(const std::vector<byte_t>& buffer, ParsedEvent& event,
                ParseError& error) {
    EventStreamParser parser(buffer);
    return parser.next(event, error);
}

void expectParseError(const std::vector<byte_t>& buffer, ParseErrorCode expected) {
    ParsedEvent event;
    ParseError error;
    CHECK(!parseFirst(buffer, event, error));
    CHECK_EQ(static_cast<int>(error.code), static_cast<int>(expected));
}

bool auditContains(const Arbitrator& arbitrator, AuditKind kind,
                   const std::string& fragment = {}) {
    for (const AuditEvent& event : arbitrator.auditLog()) {
        if (event.kind == kind &&
            (fragment.empty() || event.reason.find(fragment) != std::string::npos)) {
            return true;
        }
    }
    return false;
}

void test_legal_stream_parsing_and_batch_adjudication() {
    const std::vector<byte_t> first =
        makeEvent(FAN_OPEN_PERM, 11, 1000);
    const std::vector<byte_t> fid = makeFidRecord(
        FAN_EVENT_INFO_TYPE_DFID_NAME, 0x01020304, 0x05060708, 1,
        {static_cast<byte_t>(0xaa), static_cast<byte_t>(0xbb),
         static_cast<byte_t>(0xcc), static_cast<byte_t>(0xdd)},
        "bin");
    const std::vector<byte_t> second =
        makeEvent(FAN_OPEN_EXEC_PERM, 12, 1001, fid);
    const std::vector<byte_t> stream = concatenate(first, second);

    EventStreamParser parser(stream);
    ParsedEvent parsed_first;
    ParsedEvent parsed_second;
    ParseError error;
    CHECK(parser.next(parsed_first, error));
    CHECK_EQ(error.code, ParseErrorCode::Ok);
    CHECK(parser.next(parsed_second, error));
    CHECK_EQ(error.code, ParseErrorCode::Ok);
    CHECK(parser.atEnd());
    CHECK_EQ(parsed_first.metadata.event_len, 24u);
    CHECK_EQ(parsed_first.metadata.version, FANOTIFY_METADATA_VERSION);
    CHECK_EQ(parsed_first.metadata.metadata_len, 24u);
    CHECK_EQ(parsed_first.metadata.mask, FAN_OPEN_PERM);
    CHECK_EQ(parsed_first.metadata.fd, 11);
    CHECK_EQ(parsed_first.metadata.pid, 1000);

    CHECK_EQ(parsed_second.extensions.size(), 1u);
    CHECK_EQ(parsed_second.fids.size(), 1u);
    const FidRecord& parsed_fid = parsed_second.fids.front();
    CHECK_EQ(parsed_fid.info_type, FAN_EVENT_INFO_TYPE_DFID_NAME);
    CHECK_EQ(parsed_fid.fsid_first, static_cast<i32>(0x01020304));
    CHECK_EQ(parsed_fid.fsid_second, static_cast<i32>(0x05060708));
    CHECK_EQ(parsed_fid.handle_bytes, 4u);
    CHECK_EQ(parsed_fid.handle_type, 1u);
    CHECK_EQ(parsed_fid.opaque_handle.size(), 4u);
    CHECK_EQ(parsed_fid.name, std::string("bin"));
    CHECK(parsed_fid.has_name);

    ManualClock clock(1000);
    VectorResponseSink sink;
    ArbitratorConfig config;
    config.max_pending = 16;
    config.hard_timeout_ms = 100000;
    Arbitrator arbitrator(config, clock, sink);
    arbitrator.identities().registerDescriptor(
        11, makeIdentity(1, 100, 1000, 1001, 7, "/container/app"));
    arbitrator.identities().registerDescriptor(
        12, makeIdentity(1, 101, 1000, 1002, 8, "/container/bin/app"));

    std::vector<EventRecord> policy_events;
    arbitrator.setPolicy([&](const EventRecord& event) -> Verdict {
        policy_events.push_back(event);
        if ((event.mask & FAN_OPEN_EXEC_PERM) != 0) {
            return Verdict::deny("executable blocked by policy", true);
        }
        return Verdict::allow("open allowed by policy");
    });

    const ProcessSummary summary = arbitrator.process(stream);
    CHECK_EQ(summary.parsed_events, 2u);
    CHECK_EQ(summary.permission_events, 2u);
    CHECK_EQ(summary.pending_created, 2u);
    CHECK_EQ(summary.policy_settled, 2u);
    CHECK_EQ(summary.parse_errors, 0u);
    CHECK_EQ(arbitrator.pendingCount(), 0u);
    CHECK_EQ(sink.messages.size(), 2u);

    CHECK_EQ(sink.messages[0].ticket, 1u);
    CHECK_EQ(sink.messages[0].event_fd, 11);
    CHECK_EQ(sink.messages[0].response_mask, FAN_ALLOW);
    CHECK_EQ(sink.encoded[0][0], 11);
    CHECK_EQ(sink.encoded[0][4], static_cast<byte_t>(FAN_ALLOW));

    CHECK_EQ(sink.messages[1].ticket, 2u);
    CHECK_EQ(sink.messages[1].event_fd, 12);
    CHECK_EQ(sink.messages[1].response_mask,
             static_cast<u32>(FAN_DENY | FAN_AUDIT));
    CHECK_EQ(sink.encoded[1][4],
             static_cast<byte_t>(FAN_DENY | FAN_AUDIT));
    CHECK_EQ(sink.encoded[1][5], static_cast<byte_t>(0));
    CHECK_EQ(readLe32(sink.encoded[1].data() + 4),
             static_cast<u32>(FAN_DENY | FAN_AUDIT));

    CHECK_EQ(policy_events.size(), 2u);
    CHECK_EQ(policy_events[0].ticket, 1u);
    CHECK_EQ(policy_events[0].pid, 1000u);
    CHECK_EQ(policy_events[0].mask, FAN_OPEN_PERM);
    CHECK_EQ(policy_events[0].identity.key.mount_id, 100u);
    CHECK_EQ(policy_events[0].identity.generation, 7u);
    CHECK_EQ(policy_events[1].ticket, 2u);
    CHECK_EQ(policy_events[1].pid, 1001u);
    CHECK_EQ(policy_events[1].mask, FAN_OPEN_EXEC_PERM);
    CHECK_EQ(policy_events[1].identity.key.mount_id, 101u);
    CHECK_EQ(policy_events[1].identity.generation, 8u);

    CHECK(auditContains(arbitrator, AuditKind::VerdictAccepted));
    CHECK(auditContains(arbitrator, AuditKind::PermissionEventReceived));
}

void test_parser_rejects_malformed_lengths_and_fid_boundaries() {
    expectParseError(std::vector<byte_t>(10, 0),
                     ParseErrorCode::TruncatedMetadata);

    expectParseError(metadataBytes(24, 2), ParseErrorCode::BadVersion);
    expectParseError(metadataBytes(24, FANOTIFY_METADATA_VERSION, 20),
                     ParseErrorCode::MetadataLengthTooSmall);
    expectParseError(metadataBytes(0), ParseErrorCode::EventLengthTooSmall);
    expectParseError(metadataBytes(100),
                     ParseErrorCode::EventLengthExceedsBuffer);
    expectParseError(metadataBytes(24, FANOTIFY_METADATA_VERSION, 28),
                     ParseErrorCode::MetadataLengthExceedsEvent);

    std::vector<byte_t> bad_metadata_length =
        metadataBytes(40, FANOTIFY_METADATA_VERSION, 28);
    bad_metadata_length.insert(bad_metadata_length.end(), 16, 0);
    expectParseError(bad_metadata_length,
                     ParseErrorCode::MetadataLengthMismatch);

    std::vector<byte_t> truncated_extension = metadataBytes(26);
    truncated_extension.push_back(FAN_EVENT_INFO_TYPE_FID);
    truncated_extension.push_back(0);
    expectParseError(truncated_extension,
                     ParseErrorCode::ExtensionHeaderTruncated);

    std::vector<byte_t> bad_extension_len = metadataBytes(34);
    bad_extension_len.push_back(FAN_EVENT_INFO_TYPE_FID);
    bad_extension_len.push_back(0);
    writeLe16(bad_extension_len, 30);
    bad_extension_len.insert(bad_extension_len.end(), 6, 0);
    CHECK_EQ(bad_extension_len.size(), 34u);
    expectParseError(bad_extension_len,
                     ParseErrorCode::ExtensionLengthExceedsEvent);

    const std::vector<byte_t> fid_oob = makeFidRecord(
        FAN_EVENT_INFO_TYPE_FID, 1, 2, 1, {1, 2, 3, 4}, {}, 100);
    const std::vector<byte_t> fid_oob_event =
        makeEvent(FAN_OPEN_PERM, 13, 1002, fid_oob);
    expectParseError(fid_oob_event,
                      ParseErrorCode::FileHandleLengthOutOfRange);

    const std::vector<byte_t> unterminated_name = makeFidRecord(
        FAN_EVENT_INFO_TYPE_DFID_NAME, 1, 2, 1, {9}, "abc", 0, false);
    const std::vector<byte_t> unterminated_event =
        makeEvent(FAN_ACCESS_PERM, 14, 1003, unterminated_name);
    expectParseError(unterminated_event, ParseErrorCode::DfidNameNotTerminated);

    const std::vector<byte_t> valid_stream = concatenate(
        makeEvent(FAN_OPEN_PERM, 20, 2000),
        makeEvent(FAN_OPEN_EXEC_PERM, 21, 2001,
                  makeFidRecord(FAN_EVENT_INFO_TYPE_DFID, 3, 4, 2,
                                {0x10, 0x20, 0x30})));

    std::mt19937 rng(0x5eed1234);
    for (int iteration = 0; iteration < 500; ++iteration) {
        std::vector<byte_t> mutated = valid_stream;
        const int mode = iteration % 4;
        if (mode == 0 && !mutated.empty()) {
            mutated.resize(rng() % (mutated.size() + 1));
        } else if (mode == 1 && !mutated.empty()) {
            mutated[rng() % mutated.size()] = static_cast<byte_t>(rng() & 0xff);
        } else if (mode == 2) {
            mutated.insert(mutated.end(), rng() % 32, static_cast<byte_t>(rng()));
        } else if (mutated.size() >= 8) {
            const std::size_t offset = rng() % 8;
            putU32At(mutated, offset, static_cast<u32>(rng()));
        }

        EventStreamParser parser(mutated);
        ParsedEvent event;
        ParseError error;
        int steps = 0;
        while (parser.next(event, error)) {
            ++steps;
            CHECK(steps <= 1000);
        }
        CHECK(steps <= 1000);
    }
}

void test_duplicate_responses_and_illegal_verdicts() {
    ManualClock clock(0);
    VectorResponseSink sink;
    ArbitratorConfig config;
    config.max_pending = 16;
    config.hard_timeout_ms = 100000;
    Arbitrator arbitrator(config, clock, sink);
    arbitrator.setPolicy([](const EventRecord&) { return Verdict::deferred(); });

    CHECK_EQ(arbitrator.process(makeEvent(FAN_OPEN_PERM, 21, 101)).deferred, 1u);
    CHECK_EQ(arbitrator.pendingCount(), 1u);

    SettlementResult first = arbitrator.respond(1, Verdict::allow("first"));
    CHECK_EQ(static_cast<int>(first.status),
             static_cast<int>(SettlementStatus::Accepted));
    CHECK_EQ(sink.messages.size(), 1u);
    CHECK_EQ(sink.messages[0].response_mask, FAN_ALLOW);

    SettlementResult duplicate = arbitrator.respond(1, Verdict::deny("second"));
    CHECK_EQ(static_cast<int>(duplicate.status),
             static_cast<int>(SettlementStatus::Duplicate));
    CHECK_EQ(sink.messages.size(), 1u);
    CHECK(auditContains(arbitrator, AuditKind::DuplicateResponse));

    CHECK_EQ(arbitrator.process(makeEvent(FAN_OPEN_PERM, 22, 102)).deferred, 1u);
    const EventHandle wrong_descriptor{2, 999, 1};
    SettlementResult wrong_handle =
        arbitrator.respond(wrong_descriptor, Verdict::allow());
    CHECK_EQ(static_cast<int>(wrong_handle.status),
             static_cast<int>(SettlementStatus::HandleMismatch));
    CHECK_EQ(arbitrator.pendingCount(), 1u);
    CHECK_EQ(sink.messages.size(), 1u);

    SettlementResult wrong_generation =
        arbitrator.respondWithDescriptor(2, 22, 999, Verdict::allow());
    CHECK_EQ(static_cast<int>(wrong_generation.status),
             static_cast<int>(SettlementStatus::HandleMismatch));
    CHECK_EQ(sink.messages.size(), 1u);

    SettlementResult correct_handle =
        arbitrator.respond(EventHandle{2, 22, 1}, Verdict::allow("correct"));
    CHECK_EQ(static_cast<int>(correct_handle.status),
             static_cast<int>(SettlementStatus::Accepted));
    CHECK_EQ(sink.messages.size(), 2u);

    CHECK_EQ(arbitrator.process(makeEvent(FAN_ACCESS_PERM, 23, 103)).deferred, 1u);
    SettlementResult illegal_mask =
        arbitrator.respond(3, Verdict{0xffffu, "illegal"});
    CHECK_EQ(static_cast<int>(illegal_mask.status),
             static_cast<int>(SettlementStatus::InvalidVerdict));
    CHECK_EQ(sink.messages.size(), 3u);
    CHECK_EQ(sink.messages[2].response_mask, FAN_DENY);
    SettlementResult after_invalid = arbitrator.respond(3, Verdict::allow());
    CHECK_EQ(static_cast<int>(after_invalid.status),
             static_cast<int>(SettlementStatus::Duplicate));
    CHECK_EQ(sink.messages.size(), 3u);

    CHECK_EQ(arbitrator.process(makeEvent(FAN_OPEN_PERM, 24, 104)).deferred, 1u);
    SettlementResult both_bits =
        arbitrator.respond(4, Verdict{FAN_ALLOW | FAN_DENY, "both"});
    CHECK_EQ(static_cast<int>(both_bits.status),
             static_cast<int>(SettlementStatus::InvalidVerdict));
    CHECK_EQ(sink.messages[3].response_mask, FAN_DENY);

    CHECK_EQ(arbitrator.process(makeEvent(FAN_OPEN_PERM, 25, 105)).deferred, 1u);
    SettlementResult audit_only = arbitrator.respond(5, Verdict{FAN_AUDIT, "audit"});
    CHECK_EQ(static_cast<int>(audit_only.status),
             static_cast<int>(SettlementStatus::InvalidVerdict));
    CHECK_EQ(sink.messages[4].response_mask, FAN_DENY);

    VectorResponseSink policy_sink;
    Arbitrator policy_arb(config, clock, policy_sink);
    policy_arb.setPolicy([](const EventRecord&) {
        return Verdict{0x80u, "policy returned unknown bit"};
    });
    const ProcessSummary bad_policy =
        policy_arb.process(makeEvent(FAN_OPEN_PERM, 26, 106));
    CHECK_EQ(bad_policy.fail_closed, 1u);
    CHECK_EQ(policy_sink.messages.size(), 1u);
    CHECK_EQ(policy_sink.messages[0].response_mask, FAN_DENY);
    CHECK_EQ(policy_arb.event(1)->state, EventState::FailedClosed);
}

void test_ignore_masks_three_levels_and_modification_settlement() {
    CHECK_EQ(FAN_MARK_IGNORED_MASK, 0x00000020u);
    CHECK_EQ(FAN_MARK_IGNORED_SURV_MODIFY, 0x00000040u);

    ManualClock clock(0);
    VectorResponseSink sink;
    ArbitratorConfig config;
    config.hard_timeout_ms = 100000;
    Arbitrator arbitrator(config, clock, sink);
    int policy_calls = 0;
    arbitrator.setPolicy([&](const EventRecord&) -> Verdict {
        ++policy_calls;
        return Verdict::deny("policy should not run for ignored event");
    });

    const FileIdentity file =
        makeIdentity(7, 700, 7000, 7001, 1, "/container/secret");
    arbitrator.identities().registerDescriptor(40, file);
    const u64 temporary_rule = arbitrator.ignores().addFileIgnore(
        7, 700, 7000, 7001, FAN_OPEN_PERM, false, "temporary file ignore");
    CHECK(temporary_rule != 0);

    const std::vector<byte_t> open_event =
        makeEvent(FAN_OPEN_PERM, 40, 500);
    ProcessSummary ignored_summary = arbitrator.process(open_event);
    CHECK_EQ(ignored_summary.ignored, 1u);
    CHECK_EQ(policy_calls, 0);
    CHECK_EQ(sink.messages.size(), 0u);
    CHECK_EQ(arbitrator.pendingCount(), 0u);
    CHECK(auditContains(arbitrator, AuditKind::IgnoreMatch));

    arbitrator.notifyFileModified(file);
    std::vector<IgnoreRule> rules = arbitrator.ignores().rules();
    CHECK_EQ(rules.size(), 1u);
    CHECK(!rules.front().active);
    CHECK(auditContains(arbitrator, AuditKind::IgnoreMaskCleared));

    ProcessSummary reopened_summary = arbitrator.process(open_event);
    CHECK_EQ(reopened_summary.pending_created, 1u);
    CHECK_EQ(policy_calls, 1);
    CHECK_EQ(sink.messages.size(), 1u);
    CHECK_EQ(sink.messages[0].response_mask, FAN_DENY);
    CHECK_EQ(sink.messages[0].event_fd, 40);

    VectorResponseSink persistent_sink;
    Arbitrator persistent_arb(config, clock, persistent_sink);
    int persistent_policy_calls = 0;
    persistent_arb.setPolicy([&](const EventRecord&) -> Verdict {
        ++persistent_policy_calls;
        return Verdict::allow("should not be called");
    });
    const FileIdentity persistent_file =
        makeIdentity(8, 800, 8000, 8001, 1, "/container/cache");
    persistent_arb.identities().registerDescriptor(41, persistent_file);
    persistent_arb.ignores().addFileIgnore(
        8, 800, 8000, 8001, FAN_OPEN_PERM, true, "persistent cache ignore");

    const std::vector<byte_t> persistent_event =
        makeEvent(FAN_OPEN_PERM, 41, 501);
    CHECK_EQ(persistent_arb.process(persistent_event).ignored, 1u);
    persistent_arb.notifyFileModified(persistent_file);
    CHECK(persistent_arb.ignores().rules().front().active);
    CHECK_EQ(persistent_arb.process(persistent_event).ignored, 1u);
    CHECK_EQ(persistent_policy_calls, 0);
    CHECK_EQ(persistent_sink.messages.size(), 0u);

    VectorResponseSink scope_sink;
    Arbitrator scope_arb(config, clock, scope_sink);
    int scope_policy_calls = 0;
    scope_arb.setPolicy([&](const EventRecord&) -> Verdict {
        ++scope_policy_calls;
        return Verdict::allow("visible event");
    });

    const FileIdentity mount_file = makeIdentity(1, 10, 100, 1001);
    const FileIdentity fs_file = makeIdentity(1, 11, 200, 2001);
    const FileIdentity exact_file = makeIdentity(1, 12, 300, 3001);
    const FileIdentity other_file = makeIdentity(1, 99, 999, 9999);
    scope_arb.identities().registerDescriptor(50, mount_file);
    scope_arb.identities().registerDescriptor(51, fs_file);
    scope_arb.identities().registerDescriptor(52, exact_file);
    scope_arb.identities().registerDescriptor(53, other_file);

    scope_arb.ignores().addMountIgnore(1, 10, FAN_ACCESS_PERM);
    scope_arb.ignores().addFilesystemIgnore(1, 200, FAN_OPEN_EXEC_PERM);
    scope_arb.ignores().addFileIgnore(1, 12, 300, 3001, FAN_ACCESS_PERM);

    CHECK_EQ(scope_arb.process(makeEvent(FAN_ACCESS_PERM, 50, 600)).ignored, 1u);
    CHECK_EQ(scope_arb.process(makeEvent(FAN_OPEN_EXEC_PERM, 51, 601)).ignored, 1u);
    CHECK_EQ(scope_arb.process(makeEvent(FAN_ACCESS_PERM, 52, 602)).ignored, 1u);
    const ProcessSummary visible =
        scope_arb.process(makeEvent(FAN_OPEN_PERM, 53, 603));
    CHECK_EQ(visible.policy_settled, 1u);
    CHECK_EQ(scope_policy_calls, 1);
    CHECK_EQ(scope_sink.messages.size(), 1u);
    CHECK_EQ(scope_sink.messages[0].response_mask, FAN_ALLOW);
}

void test_mount_namespace_marks_are_scoped_and_conflicts_detected() {
    ManualClock clock(0);
    VectorResponseSink sink;
    ArbitratorConfig config;
    Arbitrator arbitrator(config, clock, sink);

    CHECK_EQ(arbitrator.namespaces().registerMount({1, 100, 111, "/namespace-a/mount"}),
             MountRegistrationResult::Added);
    CHECK_EQ(arbitrator.namespaces().registerMount({2, 100, 222, "/namespace-b/mount"}),
             MountRegistrationResult::Added);
    CHECK_EQ(arbitrator.namespaces().registerMount({1, 100, 111, "/namespace-a/mount"}),
             MountRegistrationResult::AlreadyBound);
    CHECK_EQ(arbitrator.namespaces().registerMount({1, 100, 999, "/different-fs"}),
             MountRegistrationResult::ConflictingBinding);

    const FileIdentity namespace_one = makeIdentity(1, 100, 111, 1);
    const FileIdentity namespace_two = makeIdentity(2, 100, 222, 2);
    arbitrator.identities().registerDescriptor(60, namespace_one);
    arbitrator.identities().registerDescriptor(61, namespace_two);
    arbitrator.ignores().addMountIgnore(1, 100, FAN_OPEN_PERM);

    CHECK_EQ(arbitrator.process(makeEvent(FAN_OPEN_PERM, 60, 700)).ignored, 1u);
    const ProcessSummary cross_namespace =
        arbitrator.process(makeEvent(FAN_OPEN_PERM, 61, 701));
    CHECK_EQ(cross_namespace.pending_created, 1u);
    CHECK_EQ(sink.messages.size(), 1u);

    const FileIdentity conflicting = makeIdentity(1, 100, 999, 3);
    arbitrator.identities().registerDescriptor(62, conflicting);
    const ProcessSummary conflict_summary =
        arbitrator.process(makeEvent(FAN_OPEN_PERM, 62, 702));
    CHECK_EQ(conflict_summary.fail_closed, 1u);
    CHECK(auditContains(arbitrator, AuditKind::NamespaceConflict));
    CHECK_EQ(sink.messages.size(), 2u);
    CHECK_EQ(sink.messages.back().response_mask, FAN_DENY);
}

void test_queue_overflow_fails_closed() {
    ManualClock clock(0);
    VectorResponseSink sink;
    ArbitratorConfig config;
    config.max_pending = 2;
    config.hard_timeout_ms = 100000;
    Arbitrator arbitrator(config, clock, sink);
    arbitrator.setPolicy([](const EventRecord&) { return Verdict::deferred(); });

    std::vector<byte_t> stream = makeEvent(FAN_OPEN_PERM, 70, 800);
    stream = concatenate(stream, makeEvent(FAN_OPEN_PERM, 71, 801));
    stream = concatenate(stream, makeEvent(FAN_OPEN_PERM, 72, 802));

    const ProcessSummary summary = arbitrator.process(stream);
    CHECK_EQ(summary.parsed_events, 3u);
    CHECK_EQ(summary.pending_created, 2u);
    CHECK_EQ(summary.queue_overflow_closed, 1u);
    CHECK_EQ(summary.fail_closed, 1u);
    CHECK_EQ(arbitrator.pendingCount(), 2u);
    CHECK_EQ(sink.messages.size(), 1u);
    CHECK_EQ(sink.messages[0].ticket, 3u);
    CHECK_EQ(sink.messages[0].event_fd, 72);
    CHECK_EQ(sink.messages[0].response_mask, FAN_DENY);
    CHECK(auditContains(arbitrator, AuditKind::QueueOverflow,
                        "safe watermark"));

    CHECK_EQ(arbitrator.respond(1, Verdict::allow("first queued")).status,
             SettlementStatus::Accepted);
    CHECK_EQ(arbitrator.respond(2, Verdict::allow("second queued")).status,
             SettlementStatus::Accepted);
    CHECK_EQ(arbitrator.pendingCount(), 0u);
    CHECK_EQ(sink.messages.size(), 3u);
    CHECK_EQ(sink.messages[1].event_fd, 70);
    CHECK_EQ(sink.messages[2].event_fd, 71);
}

void test_hard_timeout_fails_closed() {
    ManualClock clock(0);
    VectorResponseSink sink;
    ArbitratorConfig config;
    config.max_pending = 16;
    config.hard_timeout_ms = 100;
    Arbitrator arbitrator(config, clock, sink);
    arbitrator.setPolicy([](const EventRecord&) { return Verdict::deferred(); });

    const std::vector<byte_t> event = makeEvent(FAN_OPEN_PERM, 80, 900);
    CHECK_EQ(arbitrator.process(event).pending_created, 1u);
    CHECK_EQ(sink.messages.size(), 0u);

    clock.advance(99);
    CHECK_EQ(arbitrator.expireTimeouts(), 0u);
    CHECK_EQ(sink.messages.size(), 0u);

    clock.advance(1);
    CHECK_EQ(arbitrator.expireTimeouts(), 1u);
    CHECK_EQ(sink.messages.size(), 1u);
    CHECK_EQ(sink.messages[0].ticket, 1u);
    CHECK_EQ(sink.messages[0].event_fd, 80);
    CHECK_EQ(sink.messages[0].response_mask, FAN_DENY);

    const std::optional<EventRecord> record = arbitrator.event(1);
    CHECK(record.has_value());
    CHECK_EQ(record->state, EventState::FailedClosed);
    CHECK(record->reason.find("hard timeout") != std::string::npos);
    CHECK(auditContains(arbitrator, AuditKind::HardTimeout));

    const SettlementResult duplicate = arbitrator.respond(1, Verdict::allow());
    CHECK_EQ(static_cast<int>(duplicate.status),
             static_cast<int>(SettlementStatus::Duplicate));
    CHECK_EQ(sink.messages.size(), 1u);

    ManualClock second_clock(0);
    VectorResponseSink second_sink;
    Arbitrator second_arb(config, second_clock, second_sink);
    second_arb.setPolicy([](const EventRecord&) { return Verdict::deferred(); });
    second_arb.process(makeEvent(FAN_OPEN_PERM, 81, 901));
    second_clock.advance(150);
    const ProcessSummary next_batch =
        second_arb.process(makeEvent(FAN_ACCESS_PERM, 82, 902));
    CHECK_EQ(second_sink.messages.size(), 1u);
    CHECK_EQ(second_sink.messages[0].ticket, 1u);
    CHECK_EQ(second_sink.messages[0].response_mask, FAN_DENY);
    CHECK_EQ(next_batch.timeouts_expired, 1u);
    CHECK_EQ(next_batch.fail_closed, 1u);
    CHECK_EQ(next_batch.pending_created, 1u);
    CHECK_EQ(second_arb.pendingCount(), 1u);
}

void test_generation_drift_from_rename_replacement_fails_closed() {
    ManualClock clock(0);
    VectorResponseSink sink;
    ArbitratorConfig config;
    config.max_pending = 16;
    config.hard_timeout_ms = 100000;
    Arbitrator arbitrator(config, clock, sink);

    const FileIdentity identity =
        makeIdentity(3, 300, 3000, 3001, 11, "/bin/security-agent");
    arbitrator.identities().registerDescriptor(95, identity);

    arbitrator.setPolicy([&](const EventRecord& event) -> Verdict {
        CHECK_EQ(event.identity.generation, 11u);
        arbitrator.identities().bumpGeneration(event.identity.key);
        return Verdict::allow("allow stale handle");
    });

    const ProcessSummary summary =
        arbitrator.process(makeEvent(FAN_OPEN_EXEC_PERM, 95, 1234));
    CHECK_EQ(summary.policy_settled, 0u);
    CHECK_EQ(summary.fail_closed, 1u);
    CHECK_EQ(sink.messages.size(), 1u);
    CHECK_EQ(sink.messages[0].response_mask, FAN_DENY);
    CHECK(auditContains(arbitrator, AuditKind::GenerationDrift));
    CHECK_EQ(arbitrator.event(1)->state, EventState::FailedClosed);

    const SettlementResult late_allow = arbitrator.respond(1, Verdict::allow());
    CHECK_EQ(static_cast<int>(late_allow.status),
             static_cast<int>(SettlementStatus::Duplicate));
    CHECK_EQ(sink.messages.size(), 1u);
}

void test_daemon_self_pid_reentrancy_short_circuit() {
    ManualClock clock(0);
    VectorResponseSink sink;
    ArbitratorConfig config;
    config.daemon_pid = 4242;
    config.self_pid_action = SelfPidAction::Deny;
    config.hard_timeout_ms = 100000;
    Arbitrator arbitrator(config, clock, sink);
    int policy_calls = 0;
    arbitrator.setPolicy([&](const EventRecord&) -> Verdict {
        ++policy_calls;
        return Verdict::allow("policy must not see self event");
    });

    const ProcessSummary summary =
        arbitrator.process(makeEvent(FAN_OPEN_EXEC_PERM, 90, 4242));
    CHECK_EQ(summary.self_short_circuited, 1u);
    CHECK_EQ(policy_calls, 0);
    CHECK_EQ(sink.messages.size(), 1u);
    CHECK_EQ(sink.messages[0].event_fd, 90);
    CHECK_EQ(sink.messages[0].response_mask, FAN_DENY);
    CHECK(auditContains(arbitrator, AuditKind::SelfReentryShortCircuit,
                       "daemon-self-pid"));
    CHECK_EQ(arbitrator.pendingCount(), 0u);

    ArbitratorConfig allow_config = config;
    allow_config.self_pid_action = SelfPidAction::Allow;
    VectorResponseSink allow_sink;
    Arbitrator allow_arb(allow_config, clock, allow_sink);
    int allow_policy_calls = 0;
    allow_arb.setPolicy([&](const EventRecord&) {
        ++allow_policy_calls;
        return Verdict::deny("must not be used");
    });
    const ProcessSummary allow_summary =
        allow_arb.process(makeEvent(FAN_OPEN_PERM, 91, 4242));
    CHECK_EQ(allow_summary.self_short_circuited, 1u);
    CHECK_EQ(allow_policy_calls, 0);
    CHECK_EQ(allow_sink.messages.size(), 1u);
    CHECK_EQ(allow_sink.messages[0].response_mask, FAN_ALLOW);

    ArbitratorConfig ignore_config = config;
    ignore_config.self_pid_action = SelfPidAction::Ignore;
    VectorResponseSink ignore_sink;
    Arbitrator ignore_arb(ignore_config, clock, ignore_sink);
    const ProcessSummary ignore_summary =
        ignore_arb.process(makeEvent(FAN_ACCESS_PERM, 92, 4242));
    CHECK_EQ(ignore_summary.self_short_circuited, 1u);
    CHECK_EQ(ignore_sink.messages.size(), 0u);
    CHECK_EQ(ignore_arb.event(1)->state, EventState::Ignored);

    VectorResponseSink reentrant_sink;
    Arbitrator reentrant_arb(config, clock, reentrant_sink);
    const std::vector<byte_t> self_event =
        makeEvent(FAN_OPEN_PERM, 93, 4242);
    int outer_policy_calls = 0;
    reentrant_arb.setPolicy([&](const EventRecord& event) -> Verdict {
        ++outer_policy_calls;
        if (event.ticket == 1) {
            const ProcessSummary inner = reentrant_arb.process(self_event);
            CHECK_EQ(inner.self_short_circuited, 1u);
        }
        return Verdict::allow("outer daemon-facing event allowed");
    });

    const ProcessSummary outer =
        reentrant_arb.process(makeEvent(FAN_OPEN_PERM, 94, 1000));
    CHECK_EQ(outer.policy_settled, 1u);
    CHECK_EQ(outer_policy_calls, 1);
    CHECK_EQ(reentrant_sink.messages.size(), 2u);
    CHECK_EQ(reentrant_sink.messages[0].ticket, 2u);
    CHECK_EQ(reentrant_sink.messages[0].event_fd, 93);
    CHECK_EQ(reentrant_sink.messages[0].response_mask, FAN_DENY);
    CHECK_EQ(reentrant_sink.messages[1].ticket, 1u);
    CHECK_EQ(reentrant_sink.messages[1].event_fd, 94);
    CHECK_EQ(reentrant_sink.messages[1].response_mask, FAN_ALLOW);
    CHECK_EQ(reentrant_arb.pendingCount(), 0u);
}

void runTest(const char* name, void (*test)()) {
    try {
        test();
        std::printf("[PASS] %s\n", name);
    } catch (const std::exception& error) {
        ++g_failures;
        std::printf("[FAIL] %s: %s\n", name, error.what());
    }
}

} // namespace

int main() {
    runTest("legal_stream_parsing_and_batch_adjudication",
            test_legal_stream_parsing_and_batch_adjudication);
    runTest("parser_malformed_lengths_and_fid_boundaries",
            test_parser_rejects_malformed_lengths_and_fid_boundaries);
    runTest("duplicate_responses_and_illegal_verdicts",
            test_duplicate_responses_and_illegal_verdicts);
    runTest("ignore_masks_three_levels_and_modification",
            test_ignore_masks_three_levels_and_modification_settlement);
    runTest("mount_namespace_marks_scoped_and_conflicts",
            test_mount_namespace_marks_are_scoped_and_conflicts_detected);
    runTest("queue_overflow_fails_closed", test_queue_overflow_fails_closed);
    runTest("hard_timeout_fails_closed", test_hard_timeout_fails_closed);
    runTest("generation_drift_rename_replacement",
            test_generation_drift_from_rename_replacement_fails_closed);
    runTest("daemon_self_pid_reentrancy",
            test_daemon_self_pid_reentrancy_short_circuit);

    std::printf("\n%d checks executed, %d test failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

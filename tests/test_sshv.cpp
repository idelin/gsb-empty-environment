// Unit tests for the sshv SSHv2 handshake verification library.
// Zero external test dependencies: a tiny registry + CHECK macros.

#include "sshv/sshv.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace sshv;

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  FAIL %s:%d: CHECK(%s)\n", file, line, expression);
    }
}

void checkError(Error actual, Error expected, const char* actualExpression,
                const char* expectedExpression, const char* file, int line) {
    ++g_checks;
    if (actual != expected) {
        ++g_failures;
        std::printf("  FAIL %s:%d: %s = %s (%d); expected %s = %s (%d)\n", file, line,
                    actualExpression, errorToString(actual), static_cast<int>(actual),
                    expectedExpression, errorToString(expected), static_cast<int>(expected));
    }
}

#define CHECK(condition) ::checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_ERROR(actual, expected) \
    ::checkError((actual), (expected), #actual, #expected, __FILE__, __LINE__)

struct TestCase {
    const char* name;
    void (*function)();
};

std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*function)()) {
        testRegistry().push_back(TestCase{name, function});
    }
};

#define SSHV_TEST_CASE(name)                                                                   \
    static void name();                                                                        \
    static const TestRegistrar registrar_##name(#name, &name);                                 \
    static void name()

// Cast an SSH message enumerator to the wire byte type.
constexpr std::uint8_t MT(SshMessageType type) {
    return static_cast<std::uint8_t>(type);
}

std::vector<std::uint8_t> byteList(std::initializer_list<unsigned> values) {
    std::vector<std::uint8_t> result;
    result.reserve(values.size());
    for (unsigned value : values) {
        result.push_back(static_cast<std::uint8_t>(value));
    }
    return result;
}

void appendLine(std::vector<std::uint8_t>& out, std::string_view line) {
    const std::vector<std::uint8_t> bytes = bytesFromString(line);
    out.insert(out.end(), bytes.begin(), bytes.end());
    out.push_back(static_cast<std::uint8_t>('\r'));
    out.push_back(static_cast<std::uint8_t>('\n'));
}

void appendMessageFrame(std::vector<std::uint8_t>& out,
                        std::uint8_t type, std::string_view body = {}) {
    const std::vector<std::uint8_t> frame =
        PacketBuilder::buildMessage(type, ByteView(body));
    out.insert(out.end(), frame.begin(), frame.end());
}

void appendRawFrame(std::vector<std::uint8_t>& out,
                    const std::vector<std::uint8_t>& frame) {
    out.insert(out.end(), frame.begin(), frame.end());
}

void feedScannerText(VersionScanner& scanner, std::string_view text) {
    scanner.feed(ByteView(text));
}

Error feedInChunks(HandshakeInspector& inspector, Direction direction,
                   const std::vector<std::uint8_t>& data, std::size_t chunkSize) {
    for (std::size_t offset = 0; offset < data.size(); offset += chunkSize) {
        const std::size_t count = std::min(chunkSize, data.size() - offset);
        const Error result =
            inspector.feed(direction, ByteView(data.data() + offset, count));
        if (result != Error::Ok) {
            return result;
        }
    }
    return Error::Ok;
}

// Build a policy-clean Strict KEXINIT for the given role, with the role's
// strict marker in first position and the ext-info indicator.
KexInitMessage goodKex(Direction role, bool strict = true, bool ext = true) {
    KexInitMessage message;
    for (std::size_t i = 0; i < message.cookie.size(); ++i) {
        message.cookie[i] = static_cast<std::uint8_t>(0x20u + i);
    }

    std::vector<std::string>& kex = message.algorithms.kex;
    if (strict) {
        kex.push_back(role == Direction::Client ? kStrictClientMarker
                                                 : kStrictServerMarker);
    }
    if (ext) {
        kex.push_back(role == Direction::Client ? kExtInfoClientIndicator
                                                 : kExtInfoServerIndicator);
    }
    kex.push_back("curve25519-sha256");
    kex.push_back("diffie-hellman-group14-sha256");

    message.algorithms.serverHostKey = {"ssh-ed25519", "rsa-sha2-256",
                                        "ecdsa-sha2-nistp256"};
    message.algorithms.encryptionClientServer = {
        "aes256-gcm@openssh.com", "chacha20-poly1305@openssh.com", "aes128-ctr"};
    message.algorithms.encryptionServerClient =
        message.algorithms.encryptionClientServer;
    message.algorithms.macClientServer = {"hmac-sha2-256-etm@openssh.com",
                                           "hmac-sha2-256"};
    message.algorithms.macServerClient = message.algorithms.macClientServer;
    message.algorithms.compressionClientServer = {"none"};
    message.algorithms.compressionServerClient = {"none"};
    message.firstKexPacketFollows = false;
    message.reserved = 0;
    return message;
}

// Scripted plaintext byte transcript for one direction.
struct DirectionScript {
    Direction role = Direction::Client;
    std::string versionLine = "SSH-2.0-sshv-test_1.0";
    KexInitMessage kex = goodKex(Direction::Client);
    // Complete frames injected before the KEXINIT frame (Terrapin prefix).
    std::vector<std::vector<std::uint8_t>> prefixFrames;
    // (message type, body) frames inserted after KEXINIT and before NEWKEYS.
    std::vector<std::pair<std::uint8_t, std::string>> middleMessages;
    bool includeKexMethod = true;
    bool includeNewKeys = true;
};

std::vector<std::uint8_t> buildDirectionBytes(const DirectionScript& script) {
    std::vector<std::uint8_t> out;
    appendLine(out, script.versionLine);
    for (const std::vector<std::uint8_t>& frame : script.prefixFrames) {
        appendRawFrame(out, frame);
    }
    appendRawFrame(out, buildKexInitFrame(script.kex));
    for (const auto& middle : script.middleMessages) {
        appendMessageFrame(out, middle.first, middle.second);
    }
    if (script.includeKexMethod) {
        const std::uint8_t methodType =
            script.role == Direction::Client ? MT(SSH_MSG_KEXDH_INIT)
                                             : MT(SSH_MSG_KEXDH_REPLY);
        appendMessageFrame(out, methodType, "kex-method-payload-bytes");
    }
    if (script.includeNewKeys) {
        appendMessageFrame(out, MT(SSH_MSG_NEWKEYS));
    }
    return out;
}

SSHV_TEST_CASE(version_line_strict_parsing) {
    VersionInfo info;
    CHECK_ERROR(parseVersionLine("SSH-2.0-OpenSSH_9.6", info), Error::Ok);
    CHECK(info.major == 2u);
    CHECK(info.minor == 0u);
    CHECK(info.isSsh2);
    CHECK(info.software == "OpenSSH_9.6");
    CHECK(info.raw == "SSH-2.0-OpenSSH_9.6");

    VersionInfo withComments;
    CHECK_ERROR(parseVersionLine("SSH-2.0-OpenSSH_9.6 some comment", withComments),
                Error::Ok);
    CHECK(withComments.software == "OpenSSH_9.6");

    const std::string boundary = std::string("SSH-2.0-") + std::string(247, 'x');
    CHECK(boundary.size() == 255u);
    CHECK_ERROR(parseVersionLine(boundary, info), Error::Ok);

    const std::string tooLong = std::string("SSH-2.0-") + std::string(248, 'x');
    CHECK(tooLong.size() == 256u);
    CHECK_ERROR(parseVersionLine(tooLong, info), Error::VersionLineTooLong);

    CHECK_ERROR(parseVersionLine("SSH-1.99-OpenSSH_7.4", info), Error::VersionDowngrade);
    CHECK_ERROR(parseVersionLine("SSH-1.5-OpenSSH_3.0", info), Error::VersionDowngrade);
    CHECK_ERROR(parseVersionLine("SSH-3.0-Future", info), Error::VersionMalformed);
    CHECK_ERROR(parseVersionLine("GARBAGE-LINE", info), Error::VersionMalformed);
    CHECK_ERROR(parseVersionLine("SSH-2.0-", info), Error::VersionMalformed);
    CHECK_ERROR(parseVersionLine("SSH-2-x-Software", info), Error::VersionMalformed);
}

SSHV_TEST_CASE(version_scanner_limits_and_streaming) {
    VersionScanner scanner;
    VersionInfo info;
    feedScannerText(scanner, "junk-one\r\njunk-two\nSSH-2.0-OpenSSH_9.6\r\n");
    CHECK(scanner.poll(info) == VersionScanner::Status::Ready);
    CHECK(info.raw == "SSH-2.0-OpenSSH_9.6");
    CHECK(scanner.tail().size() == 0u);

    {
        VersionScanner limited;
        std::string data;
        for (int i = 0; i < 16; ++i) {
            data += "prelude-line\n";
        }
        data += "SSH-2.0-Ok_1\n";
        feedScannerText(limited, data);
        VersionInfo vi;
        CHECK(limited.poll(vi) == VersionScanner::Status::Ready);
    }
    {
        VersionScanner limited;
        std::string data;
        for (int i = 0; i < 17; ++i) {
            data += "prelude-line\n";
        }
        data += "SSH-2.0-Ok_1\n";
        feedScannerText(limited, data);
        VersionInfo vi;
        CHECK(limited.poll(vi) == VersionScanner::Status::Failed);
        CHECK_ERROR(limited.error(), Error::TooManyPreludeLines);
    }
    {
        VersionScanner slow;
        const std::string line = "SSH-2.0-Slow_9\r\n";
        VersionInfo vi;
        VersionScanner::Status status = VersionScanner::Status::NeedMore;
        for (char c : line) {
            slow.feed(ByteView(reinterpret_cast<const std::uint8_t*>(&c), 1u));
            status = slow.poll(vi);
            if (status != VersionScanner::Status::NeedMore) {
                break;
            }
        }
        CHECK(status == VersionScanner::Status::Ready);
        CHECK(vi.software == "Slow_9");
    }
    {
        VersionScanner mixed;
        std::vector<std::uint8_t> data = bytesFromString("SSH-2.0-Mixed_1\r\n");
        const std::vector<std::uint8_t> binaryTail = byteList({0u, 0u, 0u, 12u});
        appendRawFrame(data, binaryTail);
        mixed.feed(ByteView(data));
        VersionInfo vi;
        CHECK(mixed.poll(vi) == VersionScanner::Status::Ready);
        ByteView tail = mixed.tail();
        CHECK(tail.size() == 4u);
        CHECK(tail[0] == 0u && tail[1] == 0u && tail[2] == 0u && tail[3] == 12u);
    }
    {
        VersionScanner longLine;
        const std::string data = "SSH-2.0-" + std::string(250, 'z') + "\n";
        feedScannerText(longLine, data);
        VersionInfo vi;
        CHECK(longLine.poll(vi) == VersionScanner::Status::Failed);
        CHECK_ERROR(longLine.error(), Error::VersionLineTooLong);
    }
}

SSHV_TEST_CASE(packet_frame_validation) {
    {
        const std::vector<std::uint8_t> payload =
            byteList({MT(SSH_MSG_IGNORE), 1u, 2u, 3u});
        const std::vector<std::uint8_t> frame = PacketBuilder::build(ByteView(payload));
        PacketFramer framer;
        Frame frameView;
        framer.feed(frame);
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::Frame);
        CHECK(frameView.paddingLength >= kMinPaddingLength);
        CHECK((4u + frameView.packetLength) % static_cast<std::uint32_t>(kDefaultBlockSize) == 0u);
        CHECK(frameView.payload.size() == payload.size());
        CHECK(frameView.payload[0] == MT(SSH_MSG_IGNORE));
        CHECK(frameView.wireLength == frame.size());
        framer.consumeFrame();
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::NeedMore);
    }
    {
        // packet_length=6, padding_length=4, payload=1 -> wire length 10, not 8-aligned.
        const std::vector<std::uint8_t> frame =
            byteList({0u, 0u, 0u, 6u, 4u, MT(SSH_MSG_IGNORE), 0xAAu, 0xBBu, 0xCCu, 0xDDu});
        PacketFramer framer;
        Frame frameView;
        framer.feed(frame);
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::Error);
        CHECK_ERROR(framer.error(), Error::PaddingAlignment);
    }
    {
        // padding_length=3 (<4) but the frame is otherwise 8-aligned (P=12).
        const std::vector<std::uint8_t> frame = byteList({
            0u, 0u, 0u, 12u, 3u,
            MT(SSH_MSG_IGNORE), 1u, 2u, 3u, 4u, 5u, 6u, 7u,
            0x11u, 0x22u, 0x33u});
        PacketFramer framer;
        Frame frameView;
        framer.feed(frame);
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::Error);
        CHECK_ERROR(framer.error(), Error::PaddingLengthTooShort);
    }
    {
        // Aligned length (P=12) but padding_length claims 200 bytes.
        const std::vector<std::uint8_t> frame = byteList({0u, 0u, 0u, 12u, 200u});
        PacketFramer framer;
        Frame frameView;
        framer.feed(frame);
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::Error);
        CHECK_ERROR(framer.error(), Error::PaddingLengthInvalid);
    }
    {
        // packet_length = 300000 > default maximum 262144.
        const std::vector<std::uint8_t> header = byteList({0x00u, 0x04u, 0x93u, 0xE0u});
        PacketFramer framer;
        Frame frameView;
        framer.feed(header);
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::Error);
        CHECK_ERROR(framer.error(), Error::PacketLengthTooLarge);
    }
    {
        // Declared frame body is incomplete -> NeedMore, no error.
        const std::vector<std::uint8_t> frame =
            byteList({0u, 0u, 0u, 20u, 4u, MT(SSH_MSG_IGNORE), 1u, 2u});
        PacketFramer framer;
        Frame frameView;
        framer.feed(frame);
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::NeedMore);
        CHECK(framer.error() == Error::Ok);
    }
    {
        PacketFramer framer;
        Frame frameView;
        framer.feed(byteList({0u, 0u}));
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::NeedMore);
    }
}

SSHV_TEST_CASE(packet_builder_alignment_roundtrip) {
    const std::size_t sizes[] = {1u, 2u, 7u, 16u, 100u, 1000u, 4096u};
    for (std::size_t length : sizes) {
        const std::vector<std::uint8_t> payload(length, static_cast<std::uint8_t>(0x33u));
        const std::vector<std::uint8_t> frame = PacketBuilder::build(ByteView(payload));
        CHECK(!frame.empty());
        PacketFramer framer;
        Frame frameView;
        framer.feed(frame);
        CHECK(framer.poll(frameView) == PacketFramer::PollStatus::Frame);
        CHECK((4u + frameView.packetLength) % static_cast<std::uint32_t>(kDefaultBlockSize) == 0u);
        CHECK(frameView.paddingLength >= kMinPaddingLength);
        CHECK(frameView.payload.size() == length);
        CHECK(std::equal(payload.begin(), payload.end(), frameView.payload.ptr));
    }
}

SSHV_TEST_CASE(name_list_parsing) {
    CHECK(splitNameList("a,b,c") == std::vector<std::string>({"a", "b", "c"}));
    CHECK(splitNameList("").empty());
    CHECK(joinNameList({"x", "y"}) == "x,y");
    CHECK(isValidSshName("kex-strict-c-v00@openssh.com"));
    CHECK(!isValidSshName("bad name!"));

    ByteWriter writer;
    writeNameList(writer, {"alpha", "beta"});
    ByteReader reader(ByteView(writer.buffer()));
    std::vector<std::string> names;
    CHECK_ERROR(readNameList(reader, names), Error::Ok);
    CHECK(names == std::vector<std::string>({"alpha", "beta"}));
    CHECK(reader.eof());

    ByteWriter emptyWriter;
    writeNameList(emptyWriter, {});
    ByteReader emptyReader(ByteView(emptyWriter.buffer()));
    std::vector<std::string> emptyNames;
    CHECK_ERROR(readNameList(emptyReader, emptyNames), Error::Ok);
    CHECK(emptyNames.empty());

    const std::vector<std::uint8_t> bad =
        byteList({0u, 0u, 0u, 4u, static_cast<unsigned>('a'), ',', ',',
                  static_cast<unsigned>('b')});
    ByteReader badReader{ByteView(bad)};
    std::vector<std::string> badNames;
    CHECK_ERROR(readNameList(badReader, badNames), Error::KexInitMalformed);

    MarkerInfo middle = findMarker({"x", kStrictClientMarker, "y"}, kStrictClientMarker);
    CHECK(middle.present);
    CHECK(middle.index == 1u);
    CHECK(!middle.first);
    MarkerInfo first = findMarker({kStrictServerMarker, "x"}, kStrictServerMarker);
    CHECK(first.present);
    CHECK(first.first);
}

SSHV_TEST_CASE(weak_algorithm_policy) {
    AlgorithmPolicy policy;
    const char* weakNames[] = {
        "diffie-hellman-group1-sha1", "ssh-dss", "ssh-dss-cert-v01@openssh.com",
        "arcfour", "arcfour128", "arcfour256", "aes128-cbc", "aes256-cbc",
        "3des-cbc", "hmac-md5", "hmac-md5-96", "hmac-md5-etm@openssh.com"};
    for (const char* name : weakNames) {
        std::string rule;
        CHECK(policy.isWeak(name, &rule));
        CHECK(!rule.empty());
    }
    const char* strongNames[] = {
        "diffie-hellman-group14-sha256", "curve25519-sha256", "ssh-ed25519",
        "rsa-sha2-256", "aes128-ctr", "aes256-gcm@openssh.com",
        "chacha20-poly1305@openssh.com", "hmac-sha2-256",
        "hmac-sha2-256-etm@openssh.com", "none", kStrictClientMarker,
        kStrictServerMarker, kExtInfoClientIndicator};
    for (const char* name : strongNames) {
        CHECK(!policy.isWeak(name));
    }

    AlgorithmLists lists;
    lists.kex = {"diffie-hellman-group14-sha256", "diffie-hellman-group1-sha1"};
    lists.serverHostKey = {"ssh-ed25519", "ssh-dss"};
    lists.encryptionClientServer = {"aes128-ctr", "aes128-cbc"};
    lists.macServerClient = {"hmac-sha2-256", "hmac-md5-96"};
    const std::vector<AlgorithmViolation> violations = policy.inspect(lists);
    CHECK(violations.size() == 4u);
    bool foundDss = false;
    for (const AlgorithmViolation& violation : violations) {
        if (violation.algorithm == "ssh-dss") {
            foundDss = true;
            CHECK(violation.listIndex == 1u);
            CHECK(violation.rule == "ssh-dss*");
        }
    }
    CHECK(foundDss);
}

SSHV_TEST_CASE(kexinit_parse_encode_roundtrip) {
    const KexInitMessage original = goodKex(Direction::Client);
    const std::vector<std::uint8_t> frame = buildKexInitFrame(original);
    PacketFramer framer;
    Frame frameView;
    framer.feed(frame);
    CHECK(framer.poll(frameView) == PacketFramer::PollStatus::Frame);

    KexInitMessage parsed;
    CHECK_ERROR(parseKexInit(frameView.payload, parsed), Error::Ok);
    CHECK(parsed.cookie == original.cookie);
    CHECK(parsed.algorithms.kex == original.algorithms.kex);
    CHECK(parsed.algorithms.serverHostKey == original.algorithms.serverHostKey);
    CHECK(parsed.algorithms.encryptionClientServer ==
          original.algorithms.encryptionClientServer);
    CHECK(parsed.algorithms.macClientServer == original.algorithms.macClientServer);
    CHECK(parsed.algorithms.compressionClientServer ==
          std::vector<std::string>({"none"}));
    CHECK(parsed.algorithms.languagesClientServer.empty());
    CHECK(!parsed.firstKexPacketFollows);
    CHECK(parsed.reserved == 0u);

    const std::vector<std::uint8_t> payload = encodeKexInitPayload(original);
    CHECK(payload[0] == MT(SSH_MSG_KEXINIT));
    KexInitMessage reparsed;
    CHECK_ERROR(parseKexInit(ByteView(payload), reparsed), Error::Ok);
    CHECK(reparsed.algorithms.kex == original.algorithms.kex);

    CHECK_ERROR(parseKexInit(frameView.payload.sub(0u, 10u), parsed),
                Error::KexInitTruncated);
    std::vector<std::uint8_t> wrongType = payload;
    wrongType[0] = MT(SSH_MSG_IGNORE);
    CHECK_ERROR(parseKexInit(ByteView(wrongType), parsed), Error::KexInitMalformed);
}

SSHV_TEST_CASE(strict_machine_compliant_handshake) {
    StrictKexMachine machine;
    const KexInitMessage clientKex = goodKex(Direction::Client);
    const KexInitMessage serverKex = goodKex(Direction::Server);

    CHECK_ERROR(machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT),
                                      &clientKex),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_KEXDH_INIT),
                                      nullptr),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Client, 2u, MT(SSH_MSG_NEWKEYS),
                                      nullptr),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Server, 0u, MT(SSH_MSG_KEXINIT),
                                      &serverKex),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Server, 1u, MT(SSH_MSG_KEXDH_REPLY),
                                      nullptr),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Server, 2u, MT(SSH_MSG_NEWKEYS),
                                      nullptr),
                Error::Ok);

    CHECK(machine.strictActive());
    CHECK(machine.negotiation().strictMarkersFirst());
    CHECK(machine.negotiation().clientExtInfo);
    CHECK(machine.negotiation().serverExtInfo);
    CHECK(machine.sequenceResetDone(Direction::Client));
    CHECK(machine.sequenceResetDone(Direction::Server));
    CHECK(machine.postNewkeysExpectedSeq(Direction::Client) == 0u);
    CHECK(machine.postNewkeysExpectedSeq(Direction::Server) == 0u);
    CHECK(machine.extInfoAwaiting(Direction::Client));
    CHECK(machine.extInfoAwaiting(Direction::Server));

    CHECK_ERROR(machine.onEncrypted(Direction::Client, 0u, MT(SSH_MSG_EXT_INFO)),
                Error::Ok);
    CHECK(machine.extInfoReceived(Direction::Client));
    CHECK_ERROR(machine.onEncrypted(Direction::Server, 0u, MT(SSH_MSG_EXT_INFO)),
                Error::Ok);
    CHECK_ERROR(machine.onEncrypted(Direction::Client, 1u,
                                    MT(SSH_MSG_SERVICE_REQUEST)),
                Error::Ok);
    CHECK_ERROR(machine.onStreamEnd(Direction::Client), Error::Ok);
    CHECK_ERROR(machine.onStreamEnd(Direction::Server), Error::Ok);
}

SSHV_TEST_CASE(strict_machine_terrapin_before_kexinit) {
    StrictKexMachine machine;
    CHECK_ERROR(machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_IGNORE),
                                      nullptr),
                Error::FirstPacketNotKexInit);
    CHECK(machine.fatalError() == Error::FirstPacketNotKexInit);
    CHECK_ERROR(machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_KEXINIT),
                                     nullptr),
                Error::FirstPacketNotKexInit);

    const std::uint8_t firstPacketTypes[] = {MT(SSH_MSG_DEBUG),
                                             MT(SSH_MSG_UNIMPLEMENTED)};
    for (std::uint8_t type : firstPacketTypes) {
        StrictKexMachine other;
        CHECK_ERROR(other.onClearPacket(Direction::Server, 0u, type, nullptr),
                    Error::FirstPacketNotKexInit);
    }
}

SSHV_TEST_CASE(strict_machine_forbidden_after_kexinit) {
    const std::uint8_t forbidden[] = {MT(SSH_MSG_IGNORE), MT(SSH_MSG_DEBUG),
                                       MT(SSH_MSG_UNIMPLEMENTED)};
    for (std::uint8_t type : forbidden) {
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client);
        const KexInitMessage serverKex = goodKex(Direction::Server);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT),
                                          &clientKex),
                    Error::Ok);
        CHECK_ERROR(machine.onClearPacket(Direction::Server, 0u, MT(SSH_MSG_KEXINIT),
                                          &serverKex),
                    Error::Ok);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 1u, type, nullptr),
                    Error::ForbiddenMessageBeforeNewKeys);
    }

    // A first-position marker in one direction arms that direction's window
    // even before the peer KEXINIT has been observed.
    {
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT),
                                          &clientKex),
                    Error::Ok);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_IGNORE),
                                          nullptr),
                    Error::ForbiddenMessageBeforeNewKeys);
    }
}

SSHV_TEST_CASE(strict_machine_order_and_sequence) {
    {
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT),
                                          &clientKex),
                    Error::Ok);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 2u, MT(SSH_MSG_KEXDH_INIT),
                                          nullptr),
                    Error::SequenceDiscontinuity);
    }
    {
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT),
                                          &clientKex),
                    Error::Ok);
        CHECK_ERROR(machine.onClearPacket(Direction::Client, 1u,
                                          MT(SSH_MSG_SERVICE_REQUEST), nullptr),
                    Error::UnexpectedMessageOrder);
    }
    {
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client);
        const KexInitMessage serverKex = goodKex(Direction::Server);
        machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT), &clientKex);
        machine.onClearPacket(Direction::Server, 0u, MT(SSH_MSG_KEXINIT), &serverKex);
        machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_KEXDH_INIT), nullptr);
        machine.onClearPacket(Direction::Client, 2u, MT(SSH_MSG_NEWKEYS), nullptr);
        CHECK(machine.sequenceResetDone(Direction::Client));
        CHECK_ERROR(machine.onEncrypted(Direction::Client, 2u, MT(SSH_MSG_EXT_INFO)),
                    Error::SequenceNotReset);
    }
}

SSHV_TEST_CASE(strict_machine_ext_info_checks) {
    {
        // EXT_INFO silently stripped: the first encrypted message is another type.
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client, true, true);
        const KexInitMessage serverKex = goodKex(Direction::Server, true, true);
        machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT), &clientKex);
        machine.onClearPacket(Direction::Server, 0u, MT(SSH_MSG_KEXINIT), &serverKex);
        machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_NEWKEYS), nullptr);
        CHECK(machine.extInfoAwaiting(Direction::Client));
        CHECK_ERROR(machine.onEncrypted(Direction::Client, 0u,
                                        MT(SSH_MSG_SERVICE_REQUEST)),
                    Error::ExtInfoStripped);
    }
    {
        // EXT_INFO never arrives before the stream ends.
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client);
        const KexInitMessage serverKex = goodKex(Direction::Server);
        machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT), &clientKex);
        machine.onClearPacket(Direction::Server, 0u, MT(SSH_MSG_KEXINIT), &serverKex);
        machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_NEWKEYS), nullptr);
        CHECK_ERROR(machine.onStreamEnd(Direction::Client), Error::ExtInfoMissing);
    }
    {
        // Without ext-info indicators there is no EXT_INFO expectation.
        StrictKexMachine machine;
        const KexInitMessage clientKex = goodKex(Direction::Client, true, false);
        const KexInitMessage serverKex = goodKex(Direction::Server, true, false);
        machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT), &clientKex);
        machine.onClearPacket(Direction::Server, 0u, MT(SSH_MSG_KEXINIT), &serverKex);
        machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_NEWKEYS), nullptr);
        CHECK(!machine.extInfoAwaiting(Direction::Client));
        CHECK_ERROR(machine.onEncrypted(Direction::Client, 0u,
                                        MT(SSH_MSG_SERVICE_REQUEST)),
                    Error::Ok);
        CHECK_ERROR(machine.onStreamEnd(Direction::Client), Error::Ok);
        CHECK_ERROR(machine.onStreamEnd(Direction::Server), Error::Ok);
    }
}

SSHV_TEST_CASE(strict_machine_legacy_non_strict_mode) {
    StrictKexMachine machine;
    const KexInitMessage clientKex = goodKex(Direction::Client, false, false);
    const KexInitMessage serverKex = goodKex(Direction::Server, false, false);
    CHECK_ERROR(machine.onClearPacket(Direction::Client, 0u, MT(SSH_MSG_KEXINIT),
                                      &clientKex),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Server, 0u, MT(SSH_MSG_KEXINIT),
                                      &serverKex),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Client, 1u, MT(SSH_MSG_IGNORE),
                                      nullptr),
                Error::Ok);
    CHECK_ERROR(machine.onClearPacket(Direction::Client, 2u, MT(SSH_MSG_NEWKEYS),
                                      nullptr),
                Error::Ok);
    CHECK(!machine.strictActive());
    CHECK(!machine.sequenceResetDone(Direction::Client));
    CHECK(machine.postNewkeysExpectedSeq(Direction::Client) == 3u);
    CHECK_ERROR(machine.onEncrypted(Direction::Client, 3u, MT(SSH_MSG_SERVICE_REQUEST)),
                Error::Ok);
    CHECK_ERROR(machine.onStreamEnd(Direction::Client), Error::Ok);
}

SSHV_TEST_CASE(inspector_compliant_strict_handshake) {
    DirectionScript clientScript;
    DirectionScript serverScript;
    serverScript.role = Direction::Server;
    serverScript.kex = goodKex(Direction::Server);
    const std::vector<std::uint8_t> clientBytes = buildDirectionBytes(clientScript);
    const std::vector<std::uint8_t> serverBytes = buildDirectionBytes(serverScript);

    HandshakeInspector inspector;
    CHECK_ERROR(inspector.feed(Direction::Client, clientBytes), Error::Ok);
    CHECK_ERROR(inspector.feed(Direction::Server, serverBytes), Error::Ok);
    CHECK(inspector.healthy());
    CHECK(inspector.strictActive());
    CHECK(inspector.violations().empty());
    CHECK(inspector.version(Direction::Client).isSsh2);
    CHECK(inspector.version(Direction::Server).software == "sshv-test_1.0");
    CHECK(inspector.newKeysSeen(Direction::Client));
    CHECK(inspector.newKeysSeen(Direction::Server));
    CHECK(inspector.clearSequence(Direction::Client) == 3u);
    CHECK(inspector.clearSequence(Direction::Server) == 3u);
    CHECK(inspector.postNewkeysSequence(Direction::Client) == 0u);
    CHECK(inspector.postNewkeysSequence(Direction::Server) == 0u);
    CHECK(inspector.machine().extInfoAwaiting(Direction::Client));

    CHECK_ERROR(inspector.observeEncrypted(Direction::Client, MT(SSH_MSG_EXT_INFO), 0u),
                Error::Ok);
    CHECK_ERROR(inspector.observeEncrypted(Direction::Server, MT(SSH_MSG_EXT_INFO), 0u),
                Error::Ok);
    CHECK_ERROR(inspector.observeEncrypted(Direction::Client,
                                           MT(SSH_MSG_SERVICE_REQUEST), 1u),
                Error::Ok);
    CHECK_ERROR(inspector.finalize(), Error::Ok);
}

SSHV_TEST_CASE(inspector_chunked_streaming) {
    DirectionScript clientScript;
    DirectionScript serverScript;
    serverScript.role = Direction::Server;
    serverScript.kex = goodKex(Direction::Server);
    const std::vector<std::uint8_t> clientBytes = buildDirectionBytes(clientScript);
    const std::vector<std::uint8_t> serverBytes = buildDirectionBytes(serverScript);

    HandshakeInspector inspector;
    CHECK_ERROR(feedInChunks(inspector, Direction::Client, clientBytes, 1u), Error::Ok);
    CHECK_ERROR(feedInChunks(inspector, Direction::Server, serverBytes, 3u), Error::Ok);
    CHECK(inspector.healthy());
    CHECK(inspector.strictActive());
    CHECK_ERROR(inspector.observeEncrypted(Direction::Client, MT(SSH_MSG_EXT_INFO), 0u),
                Error::Ok);
    CHECK_ERROR(inspector.observeEncrypted(Direction::Server, MT(SSH_MSG_EXT_INFO), 0u),
                Error::Ok);
    CHECK_ERROR(inspector.finalize(), Error::Ok);
}

SSHV_TEST_CASE(inspector_terrapin_ignore_before_kexinit) {
    DirectionScript script;
    script.prefixFrames.push_back(
        PacketBuilder::buildMessage(MT(SSH_MSG_IGNORE), ByteView("injected-before-kexinit")));
    const std::vector<std::uint8_t> bytes = buildDirectionBytes(script);

    HandshakeInspector inspector;
    CHECK_ERROR(inspector.feed(Direction::Client, bytes), Error::FirstPacketNotKexInit);
    CHECK_ERROR(inspector.error(), Error::FirstPacketNotKexInit);

    HandshakeInspector chunked;
    CHECK_ERROR(feedInChunks(chunked, Direction::Client, bytes, 5u),
                Error::FirstPacketNotKexInit);
}

SSHV_TEST_CASE(inspector_terrapin_ignore_during_kexinit) {
    DirectionScript serverScript;
    serverScript.role = Direction::Server;
    serverScript.kex = goodKex(Direction::Server);
    const std::vector<std::uint8_t> serverBytes = buildDirectionBytes(serverScript);

    const std::uint8_t controls[] = {MT(SSH_MSG_IGNORE), MT(SSH_MSG_DEBUG),
                                     MT(SSH_MSG_UNIMPLEMENTED)};
    for (std::uint8_t control : controls) {
        DirectionScript clientScript;
        clientScript.middleMessages.push_back(
            std::make_pair(control, std::string("terrapin-injection")));
        const std::vector<std::uint8_t> clientBytes = buildDirectionBytes(clientScript);

        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Server, serverBytes), Error::Ok);
        CHECK_ERROR(inspector.feed(Direction::Client, clientBytes),
                    Error::ForbiddenMessageBeforeNewKeys);
    }

    {
        DirectionScript clientScript;
        clientScript.middleMessages.push_back(
            std::make_pair(MT(SSH_MSG_IGNORE), std::string()));
        const std::vector<std::uint8_t> clientBytes = buildDirectionBytes(clientScript);
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Server, serverBytes), Error::Ok);
        CHECK_ERROR(feedInChunks(inspector, Direction::Client, clientBytes, 7u),
                    Error::ForbiddenMessageBeforeNewKeys);
    }
}

SSHV_TEST_CASE(inspector_misaligned_padding_rejected) {
    {
        std::vector<std::uint8_t> data = bytesFromString("SSH-2.0-BadPad_1\r\n");
        const std::vector<std::uint8_t> bad = byteList({
            0u, 0u, 0u, 6u, 4u, MT(SSH_MSG_IGNORE), 0xAAu, 0xBBu, 0xCCu, 0xDDu});
        appendRawFrame(data, bad);
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, data), Error::PaddingAlignment);
    }
    {
        std::vector<std::uint8_t> data = bytesFromString("SSH-2.0-ShortPad_1\r\n");
        const std::vector<std::uint8_t> bad = byteList({
            0u, 0u, 0u, 12u, 3u,
            MT(SSH_MSG_IGNORE), 1u, 2u, 3u, 4u, 5u, 6u, 7u,
            0x11u, 0x22u, 0x33u});
        appendRawFrame(data, bad);
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, data),
                    Error::PaddingLengthTooShort);
    }
    {
        std::vector<std::uint8_t> data = bytesFromString("SSH-2.0-BigLength_1\r\n");
        const std::vector<std::uint8_t> huge = byteList({0x00u, 0x10u, 0x00u, 0x00u});
        appendRawFrame(data, huge);
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, data),
                    Error::PacketLengthTooLarge);
    }
}

SSHV_TEST_CASE(inspector_ssh199_downgrade_intercepted) {
    HandshakeInspector inspector;
    CHECK_ERROR(inspector.feedText(Direction::Client, "SSH-1.99-OpenSSH_7.9p1\r\n"),
                Error::VersionDowngrade);

    HandshakeInspector legacy;
    CHECK_ERROR(legacy.feed(Direction::Server, bytesFromString("SSH-1.5-OpenSSH_2.9\r\n")),
                Error::VersionDowngrade);

    HandshakeInspector v2;
    CHECK_ERROR(v2.feedText(Direction::Client, "SSH-2.0-Good_1\r\n"), Error::Ok);
    CHECK(v2.version(Direction::Client).isSsh2);
}

SSHV_TEST_CASE(inspector_weak_algorithms_blocked) {
    {
        DirectionScript script;
        script.kex = goodKex(Direction::Client);
        script.kex.algorithms.serverHostKey.push_back("ssh-dss");
        const std::vector<std::uint8_t> bytes = buildDirectionBytes(script);
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, bytes),
                    Error::WeakAlgorithmDetected);
        CHECK(!inspector.violations().empty());
        bool foundDss = false;
        for (const SessionViolation& violation : inspector.violations()) {
            if (violation.violation.algorithm == "ssh-dss") {
                foundDss = true;
                CHECK(violation.direction == Direction::Client);
                CHECK(violation.violation.listIndex == 1u);
            }
        }
        CHECK(foundDss);
    }

    const std::pair<std::size_t, std::string> cases[] = {
        {0u, "diffie-hellman-group1-sha1"},
        {2u, "arcfour256"},
        {3u, "aes256-cbc"},
        {4u, "hmac-md5-96"},
    };
    for (const auto& testCase : cases) {
        DirectionScript script;
        script.kex = goodKex(Direction::Client);
        script.kex.algorithms.listAt(testCase.first).push_back(testCase.second);
        const std::vector<std::uint8_t> bytes = buildDirectionBytes(script);
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, bytes),
                    Error::WeakAlgorithmDetected);
        bool reported = false;
        for (const SessionViolation& violation : inspector.violations()) {
            if (violation.violation.algorithm == testCase.second) {
                reported = true;
            }
        }
        CHECK(reported);
    }
}

SSHV_TEST_CASE(inspector_sequence_reset_verification) {
    DirectionScript clientScript;
    DirectionScript serverScript;
    serverScript.role = Direction::Server;
    serverScript.kex = goodKex(Direction::Server);
    const std::vector<std::uint8_t> clientBytes = buildDirectionBytes(clientScript);
    const std::vector<std::uint8_t> serverBytes = buildDirectionBytes(serverScript);

    HandshakeInspector inspector;
    CHECK_ERROR(inspector.feed(Direction::Client, clientBytes), Error::Ok);
    CHECK_ERROR(inspector.feed(Direction::Server, serverBytes), Error::Ok);
    CHECK(inspector.machine().sequenceResetDone(Direction::Client));
    CHECK(inspector.machine().sequenceResetDone(Direction::Server));
    CHECK(inspector.postNewkeysSequence(Direction::Client) == 0u);
    CHECK(inspector.postNewkeysSequence(Direction::Server) == 0u);

    HandshakeInspector stale;
    CHECK_ERROR(stale.feed(Direction::Client, clientBytes), Error::Ok);
    CHECK_ERROR(stale.feed(Direction::Server, serverBytes), Error::Ok);
    CHECK_ERROR(stale.observeEncrypted(Direction::Client, MT(SSH_MSG_EXT_INFO), 2u),
                Error::SequenceNotReset);

    CHECK_ERROR(inspector.observeEncrypted(Direction::Client, MT(SSH_MSG_EXT_INFO), 0u),
                Error::Ok);
    CHECK(inspector.postNewkeysSequence(Direction::Client) == 1u);
}

SSHV_TEST_CASE(inspector_ext_info_stripped_and_missing) {
    DirectionScript clientScript;
    DirectionScript serverScript;
    serverScript.role = Direction::Server;
    serverScript.kex = goodKex(Direction::Server);
    const std::vector<std::uint8_t> clientBytes = buildDirectionBytes(clientScript);
    const std::vector<std::uint8_t> serverBytes = buildDirectionBytes(serverScript);

    {
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, clientBytes), Error::Ok);
        CHECK_ERROR(inspector.feed(Direction::Server, serverBytes), Error::Ok);
        CHECK_ERROR(inspector.observeEncrypted(Direction::Client,
                                              MT(SSH_MSG_SERVICE_REQUEST), 0u),
                    Error::ExtInfoStripped);
    }
    {
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, clientBytes), Error::Ok);
        CHECK_ERROR(inspector.feed(Direction::Server, serverBytes), Error::Ok);
        CHECK_ERROR(inspector.finalize(), Error::ExtInfoMissing);
    }
    {
        HandshakeInspector inspector;
        CHECK_ERROR(inspector.feed(Direction::Client, clientBytes), Error::Ok);
        CHECK_ERROR(inspector.feed(Direction::Server, serverBytes), Error::Ok);
        CHECK_ERROR(inspector.observeEncrypted(Direction::Client, MT(SSH_MSG_EXT_INFO), 0u),
                    Error::Ok);
        CHECK_ERROR(inspector.observeEncrypted(Direction::Server, MT(SSH_MSG_EXT_INFO), 0u),
                    Error::Ok);
        CHECK_ERROR(inspector.finalize(), Error::Ok);
    }
}

SSHV_TEST_CASE(inspector_require_strict_config) {
    DirectionScript legacyClient;
    legacyClient.kex = goodKex(Direction::Client, false, false);
    DirectionScript legacyServer;
    legacyServer.role = Direction::Server;
    legacyServer.kex = goodKex(Direction::Server, false, false);
    const std::vector<std::uint8_t> legacyClientBytes = buildDirectionBytes(legacyClient);
    const std::vector<std::uint8_t> legacyServerBytes = buildDirectionBytes(legacyServer);

    InspectorConfig config;
    config.requireStrictKex = true;
    {
        HandshakeInspector inspector(config);
        CHECK_ERROR(inspector.feed(Direction::Client, legacyClientBytes), Error::Ok);
        CHECK_ERROR(inspector.feed(Direction::Server, legacyServerBytes), Error::Ok);
        CHECK_ERROR(inspector.finalize(), Error::StrictKexNotNegotiated);
    }

    DirectionScript strictClient;
    DirectionScript strictServer;
    strictServer.role = Direction::Server;
    strictServer.kex = goodKex(Direction::Server);
    const std::vector<std::uint8_t> strictClientBytes = buildDirectionBytes(strictClient);
    const std::vector<std::uint8_t> strictServerBytes = buildDirectionBytes(strictServer);
    {
        HandshakeInspector inspector(config);
        CHECK_ERROR(inspector.feed(Direction::Client, strictClientBytes), Error::Ok);
        CHECK_ERROR(inspector.feed(Direction::Server, strictServerBytes), Error::Ok);
        CHECK_ERROR(inspector.observeEncrypted(Direction::Client, MT(SSH_MSG_EXT_INFO), 0u),
                    Error::Ok);
        CHECK_ERROR(inspector.observeEncrypted(Direction::Server, MT(SSH_MSG_EXT_INFO), 0u),
                    Error::Ok);
        CHECK_ERROR(inspector.finalize(), Error::Ok);
    }
}

SSHV_TEST_CASE(negotiation_marker_position_semantics) {
    AlgorithmLists clientLists;
    clientLists.kex = {"something-before", kStrictClientMarker, kExtInfoClientIndicator};
    AlgorithmLists serverLists;
    serverLists.kex = {kStrictServerMarker, kExtInfoServerIndicator};
    const Negotiation negotiation = evaluateNegotiation(clientLists, serverLists);
    CHECK(negotiation.clientStrictMarker);
    CHECK(!negotiation.clientStrictMarkerFirst);
    CHECK(negotiation.serverStrictMarker);
    CHECK(negotiation.serverStrictMarkerFirst);
    CHECK(negotiation.strictEnabled());
    CHECK(!negotiation.strictMarkersFirst());
    CHECK(negotiation.clientExtInfo);
    CHECK(negotiation.serverExtInfo);
}

}  // namespace

int main() {
    std::printf("sshv unit tests: %zu test cases\n", testRegistry().size());
    for (const TestCase& testCase : testRegistry()) {
        std::printf("[ RUN  ] %s\n", testCase.name);
        testCase.function();
    }
    std::printf("\n==== %d checks, %d failures ====\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

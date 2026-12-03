#include "tacacs/tacacs.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, std::string_view name) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL: " << name << '\n';
    }
}

void check(const tacacs::Status& status, std::string_view name) {
    check(status.is_ok(), name);
}

void check(
    const tacacs::SessionAdmitResult& result,
    std::string_view name) {
    check(result.is_ok(), name);
}

void check_error(
    const tacacs::Status& status,
    tacacs::ErrorCode expected,
    std::string_view name) {
    check(
        !status && status.code == expected,
        name);
}

tacacs::Bytes hex_to_bytes(std::string_view hex) {
    tacacs::Bytes bytes;
    for (std::size_t index = 0; index + 1 < hex.size(); index += 2) {
        auto digit = [](char ch) -> std::uint8_t {
            if (ch >= '0' && ch <= '9') {
                return static_cast<std::uint8_t>(ch - '0');
            }
            if (ch >= 'a' && ch <= 'f') {
                return static_cast<std::uint8_t>(ch - 'a' + 10);
            }
            if (ch >= 'A' && ch <= 'F') {
                return static_cast<std::uint8_t>(ch - 'A' + 10);
            }
            return 0;
        };
        bytes.push_back(static_cast<std::uint8_t>(
            (digit(hex[index]) << 4U) | digit(hex[index + 1])));
    }
    return bytes;
}

tacacs::Bytes md5_callback(const tacacs::Bytes& input) {
    return tacacs::md5_hash(input);
}

tacacs::Bytes make_packet(
    tacacs::MessageType type,
    std::uint8_t seq_no,
    std::uint8_t flags,
    std::uint32_t session_id,
    const tacacs::Bytes& plaintext_body,
    const tacacs::Bytes& shared_secret) {
    tacacs::Header header;
    header.type = type;
    header.seq_no = seq_no;
    header.flags = flags;
    header.session_id = session_id;
    header.length = static_cast<std::uint32_t>(plaintext_body.size());

    auto encoded_header = tacacs::encode_header(header);
    if (!encoded_header) {
        ++g_failures;
        std::cerr << "FAIL: test packet header encoding: "
                  << encoded_header.status.detail << '\n';
        return {};
    }

    tacacs::Bytes packet = std::move(encoded_header.value);
    if ((flags & tacacs::kUnencryptedFlag) != 0U) {
        packet.insert(
            packet.end(), plaintext_body.begin(), plaintext_body.end());
        return packet;
    }

    auto encrypted = tacacs::tacacs_crypt(
        header, shared_secret, md5_callback, plaintext_body);
    if (!encrypted) {
        ++g_failures;
        std::cerr << "FAIL: test packet encryption: "
                  << encrypted.status.detail << '\n';
        return {};
    }
    packet.insert(
        packet.end(), encrypted.value.begin(), encrypted.value.end());
    return packet;
}

struct DecodedPacket {
    tacacs::Header header;
    tacacs::Bytes body;
};

bool decode_packet(
    const tacacs::Bytes& packet,
    tacacs::HeaderRole role,
    const tacacs::Bytes& shared_secret,
    bool allow_plaintext,
    DecodedPacket& decoded,
    std::string_view name) {
    tacacs::HeaderLimits limits;
    limits.max_body_length = 65535;
    limits.allow_unencrypted = allow_plaintext;
    auto parsed = tacacs::parse_header(packet, limits, role);
    if (!parsed) {
        check(false, name);
        return false;
    }
    decoded.header = parsed.value;
    decoded.body.assign(
        packet.begin() +
            static_cast<std::ptrdiff_t>(tacacs::kHeaderSize),
        packet.end());
    if ((decoded.header.flags & tacacs::kUnencryptedFlag) == 0U) {
        auto decrypted = tacacs::tacacs_crypt(
            decoded.header, shared_secret, md5_callback, decoded.body);
        if (!decrypted) {
            check(false, name);
            return false;
        }
        decoded.body = std::move(decrypted.value);
    }
    check(true, name);
    return true;
}

tacacs::AuthorArgument arg(
    std::string key,
    std::string value,
    bool optional = false) {
    tacacs::AuthorArgument result;
    result.key = std::move(key);
    result.value = std::move(value);
    result.optional = optional;
    result.raw = result.key;
    result.raw.push_back(optional ? '*' : '=');
    result.raw += result.value;
    return result;
}

tacacs::Bytes manual_author_request_body(
    const tacacs::AuthorRequest& request,
    const std::vector<std::string>& raw_args) {
    tacacs::Bytes body;
    body.push_back(static_cast<std::uint8_t>(request.username.size()));
    body.push_back(request.authen_method);
    body.push_back(request.priv_lvl);
    body.push_back(request.authen_type);
    body.push_back(request.service);
    body.push_back(static_cast<std::uint8_t>(request.user.size()));
    body.push_back(static_cast<std::uint8_t>(request.port.size()));
    body.push_back(static_cast<std::uint8_t>(request.rem_addr.size()));
    body.push_back(static_cast<std::uint8_t>(raw_args.size()));
    for (const std::string& raw : raw_args) {
        body.push_back(static_cast<std::uint8_t>(raw.size()));
    }
    body.insert(
        body.end(), request.username.begin(), request.username.end());
    body.insert(body.end(), request.user.begin(), request.user.end());
    body.insert(body.end(), request.port.begin(), request.port.end());
    body.insert(
        body.end(), request.rem_addr.begin(), request.rem_addr.end());
    for (const std::string& raw : raw_args) {
        body.insert(body.end(), raw.begin(), raw.end());
    }
    return body;
}

tacacs::PolicyStore make_policy_store() {
    tacacs::PolicyStore store;
    tacacs::PrincipalPolicy admin;
    admin.username = "admin";
    admin.max_priv_lvl = 10;
    admin.allowed_commands = {"show", "configure"};
    admin.blocked_cmd_arg_patterns = {"*reload*", "*factory*"};
    check(store.add(admin), "policy accepts valid principal");

    tacacs::PrincipalPolicy ro;
    ro.username = "viewer";
    ro.max_priv_lvl = 3;
    ro.allowed_commands = {"show *"};
    check(store.add(ro), "policy accepts second principal");
    return store;
}

tacacs::PasswordVerifier make_verifier() {
    return [](const std::string& username,
              const std::string& credential,
              const tacacs::AuthenStart&) {
        return username == "admin" && credential == "s3cr3t";
    };
}

void test_md5_and_crypto() {
    check(
        tacacs::md5_hash({}) ==
            hex_to_bytes("d41d8cd98f00b204e9800998ecf8427e"),
        "MD5 empty vector");
    check(
        tacacs::md5_hash({'a', 'b', 'c'}) ==
            hex_to_bytes("900150983cd24fb0d6963f7d28e17f72"),
        "MD5 abc vector");

    tacacs::Header header;
    header.session_id = 0x01020304U;
    header.seq_no = 1;
    tacacs::Bytes secret = {'s', 'e', 'c', 'r', 'e', 't'};
    tacacs::Bytes plaintext = {
        0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U,
        0x08U, 0x09U, 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU, 0x0FU,
        0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U, 0x16U, 0x17U,
        0x18U, 0x19U, 0x1AU, 0x1BU, 0x1CU, 0x1DU, 0x1EU, 0x1FU,
        0x20U};

    auto encrypted = tacacs::tacacs_crypt(
        header, secret, md5_callback, plaintext);
    check(static_cast<bool>(encrypted), "TACACS+ stream encrypt succeeds");
    auto decrypted = tacacs::tacacs_crypt(
        header, secret, md5_callback, encrypted.value);
    check(
        static_cast<bool>(decrypted) && decrypted.value == plaintext,
        "TACACS+ stream crypt round-trips");

    tacacs::Bytes pad_prefix;
    pad_prefix.push_back(0x01U);
    pad_prefix.push_back(0x02U);
    pad_prefix.push_back(0x03U);
    pad_prefix.push_back(0x04U);
    pad_prefix.insert(
        pad_prefix.end(), secret.begin(), secret.end());
    pad_prefix.push_back(header.version_byte());
    pad_prefix.push_back(header.seq_no);
    tacacs::Bytes first_pad = tacacs::md5_hash(pad_prefix);
    check(
        encrypted.value[0] == static_cast<std::uint8_t>(
                                  plaintext[0] ^ first_pad[0]),
        "first cipher block uses RFC 8907 pad input");

    tacacs::Bytes second_input = pad_prefix;
    second_input.insert(
        second_input.end(), first_pad.begin(), first_pad.end());
    tacacs::Bytes second_pad = tacacs::md5_hash(second_input);
    check(
        encrypted.value[16] == static_cast<std::uint8_t>(
                                   plaintext[16] ^ second_pad[0]),
        "subsequent cipher block chains previous pad");

    auto empty_secret = tacacs::tacacs_crypt(
        header, {}, md5_callback, plaintext);
    check_error(
        empty_secret.status,
        tacacs::ErrorCode::EmptySecret,
        "empty shared secret is rejected");

    tacacs::HashFunction bad_hash = [](const tacacs::Bytes&) {
        return tacacs::Bytes(15, 0);
    };
    auto bad_output =
        tacacs::tacacs_crypt(header, secret, bad_hash, plaintext);
    check_error(
        bad_output.status,
        tacacs::ErrorCode::InvalidHashOutput,
        "non-16-byte hash output is rejected");

    tacacs::Header other_seq = header;
    other_seq.seq_no = 3;
    auto different = tacacs::tacacs_crypt(
        other_seq, secret, md5_callback, plaintext);
    check(
        different && different.value != encrypted.value,
        "different sequence numbers produce different keystreams");
}

void test_header_validation() {
    const std::uint32_t sid = 0xA1B2C3D4U;
    tacacs::Bytes body = {'x', 'y', 'z'};
    tacacs::Bytes secret = {'s'};

    auto valid = make_packet(
        tacacs::MessageType::Authen, 1, 0, sid, body, secret);
    auto parsed = tacacs::parse_header(
        valid, tacacs::HeaderLimits{}, tacacs::HeaderRole::ClientRequest);
    check(static_cast<bool>(parsed), "valid 12-byte header parses");
    check(
        parsed.value.major_version == 0x0CU &&
            parsed.value.minor_version == 0x00U &&
            parsed.value.session_id == sid &&
            parsed.value.length == body.size(),
        "header fields are decoded as big-endian values");
    check(tacacs::kHeaderSize == 12, "header size is 12 bytes");

    auto plaintext_packet = make_packet(
        tacacs::MessageType::Authen,
        1,
        tacacs::kUnencryptedFlag,
        sid,
        body,
        secret);
    auto plaintext_result = tacacs::parse_header(
        plaintext_packet,
        tacacs::HeaderLimits{},
        tacacs::HeaderRole::ClientRequest);
    check_error(
        plaintext_result.status,
        tacacs::ErrorCode::PlaintextForbidden,
        "plaintext downgrade is rejected by default");

    tacacs::HeaderLimits allow_plaintext;
    allow_plaintext.allow_unencrypted = true;
    auto allowed_plaintext = tacacs::parse_header(
        plaintext_packet,
        allow_plaintext,
        tacacs::HeaderRole::ClientRequest);
    check(
        static_cast<bool>(allowed_plaintext),
        "plaintext is accepted only when policy explicitly enables it");

    auto reserved = make_packet(
        tacacs::MessageType::Authen, 1, 0, sid, body, secret);
    reserved[3] = 0x02U;
    auto reserved_result = tacacs::parse_header(
        reserved, tacacs::HeaderLimits{}, tacacs::HeaderRole::ClientRequest);
    check_error(
        reserved_result.status,
        tacacs::ErrorCode::ReservedHeaderFlag,
        "reserved header flag is rejected");

    auto bad_major = valid;
    bad_major[0] = 0xB0U;
    auto bad_major_result = tacacs::parse_header(
        bad_major, tacacs::HeaderLimits{}, tacacs::HeaderRole::ClientRequest);
    check_error(
        bad_major_result.status,
        tacacs::ErrorCode::InvalidMajorVersion,
        "non-0xC major version is rejected");

    auto bad_minor = valid;
    bad_minor[0] = 0xC2U;
    auto bad_minor_result = tacacs::parse_header(
        bad_minor, tacacs::HeaderLimits{}, tacacs::HeaderRole::ClientRequest);
    check_error(
        bad_minor_result.status,
        tacacs::ErrorCode::InvalidMinorVersion,
        "undefined minor version is rejected");

    auto bad_type = valid;
    bad_type[1] = 0x04U;
    auto bad_type_result = tacacs::parse_header(
        bad_type, tacacs::HeaderLimits{}, tacacs::HeaderRole::ClientRequest);
    check_error(
        bad_type_result.status,
        tacacs::ErrorCode::InvalidMessageType,
        "unknown message type is rejected");

    auto even_client_seq = make_packet(
        tacacs::MessageType::Authen, 2, 0, sid, body, secret);
    auto even_client_result = tacacs::parse_header(
        even_client_seq,
        tacacs::HeaderLimits{},
        tacacs::HeaderRole::ClientRequest);
    check_error(
        even_client_result.status,
        tacacs::ErrorCode::InvalidSequence,
        "client even sequence number is rejected");

    auto odd_server_seq = make_packet(
        tacacs::MessageType::Authen, 1, 0, sid, body, secret);
    auto odd_server_result = tacacs::parse_header(
        odd_server_seq,
        tacacs::HeaderLimits{},
        tacacs::HeaderRole::ServerReply);
    check_error(
        odd_server_result.status,
        tacacs::ErrorCode::InvalidSequence,
        "server odd sequence number is rejected");

    auto zero_sid = valid;
    zero_sid[4] = 0;
    zero_sid[5] = 0;
    zero_sid[6] = 0;
    zero_sid[7] = 0;
    auto zero_sid_result = tacacs::parse_header(
        zero_sid,
        tacacs::HeaderLimits{},
        tacacs::HeaderRole::ClientRequest);
    check_error(
        zero_sid_result.status,
        tacacs::ErrorCode::ZeroSessionId,
        "zero session_id is rejected");

    auto short_packet = valid;
    short_packet.pop_back();
    auto short_result = tacacs::parse_header(
        short_packet,
        tacacs::HeaderLimits{},
        tacacs::HeaderRole::ClientRequest);
    check_error(
        short_result.status,
        tacacs::ErrorCode::LengthMismatch,
        "truncated body does not match header length");

    auto long_packet = valid;
    long_packet.push_back(0x00U);
    auto long_result = tacacs::parse_header(
        long_packet,
        tacacs::HeaderLimits{},
        tacacs::HeaderRole::ClientRequest);
    check_error(
        long_result.status,
        tacacs::ErrorCode::LengthMismatch,
        "trailing bytes beyond header length are rejected");

    tacacs::HeaderLimits tiny_limit;
    tiny_limit.max_body_length = 2;
    auto oversized = tacacs::parse_header(
        valid, tiny_limit, tacacs::HeaderRole::ClientRequest);
    check_error(
        oversized.status,
        tacacs::ErrorCode::PayloadTooLarge,
        "policy body-size limit is enforced");
}

void test_session_tracker() {
    const std::uint32_t sid = 0x10203040U;
    tacacs::SessionTracker tracker(8);
    auto first = tracker.admit(sid, 1);
    check(
        first && first.admission == tacacs::SessionAdmission::NewSession,
        "new session starts at sequence 1");
    auto second = tracker.admit(sid, 3);
    check(
        second &&
            second.admission == tacacs::SessionAdmission::ContinuingSession,
        "session advances by two");

    auto replay = tracker.admit(sid, 1);
    check_error(
        replay.status,
        tacacs::ErrorCode::SequenceOutOfOrder,
        "replayed in-session sequence is rejected");
    check(
        !tracker.admit(sid, 5),
        "terminated session cannot resume after sequence violation");

    tacacs::SessionTracker cross_connection(8);
    check(
        cross_connection.admit(0x55667788U, 1),
        "original session admitted");
    check(
        cross_connection.finish(0x55667788U),
        "original session finished");
    auto cross_replay = cross_connection.admit(0x55667788U, 1);
    check_error(
        cross_replay.status,
        tacacs::ErrorCode::DuplicateSession,
        "finished session_id cannot be replayed across connections");

    tacacs::SessionTracker wrapping(8);
    check(wrapping.admit(0x99AABBCCU, 1), "wrap test session starts");
    for (std::uint8_t seq = 3; seq <= 253; seq = static_cast<std::uint8_t>(seq + 2)) {
        auto result = wrapping.admit(0x99AABBCCU, seq);
        check(result, "wrap test accepts sequence before 0xFF");
    }
    auto wrap = wrapping.admit(0x99AABBCCU, 0xFFU);
    check_error(
        wrap.status,
        tacacs::ErrorCode::SequenceWrap,
        "sequence 0xFF terminates before wrap-around");

    auto mismatch = wrapping.admit(0x99AABBCCU, 1);
    check_error(
        mismatch.status,
        tacacs::ErrorCode::DuplicateSession,
        "wrapped session cannot be reopened");
}

void test_body_parsers_and_serializers() {
    tacacs::AuthenStart start;
    start.user = "admin";
    start.port = "tty0";
    start.rem_addr = "10.0.0.1";
    start.priv_lvl = 5;
    auto encoded_start = tacacs::encode_authen_start(start);
    check(static_cast<bool>(encoded_start), "authentication START encodes");
    auto parsed_start = tacacs::parse_authen_start(encoded_start.value);
    check(
        parsed_start && parsed_start.value.user == start.user &&
            parsed_start.value.priv_lvl == 5,
        "authentication START round-trips");

    tacacs::Bytes broken_start = encoded_start.value;
    broken_start[4] = 0;
    auto broken = tacacs::parse_authen_start(broken_start);
    check_error(
        broken.status,
        tacacs::ErrorCode::LengthFieldsMismatch,
        "authentication START length fields must exactly match body");

    tacacs::AuthenContinue cont;
    cont.user_msg = "s3cr3t";
    auto encoded_continue = tacacs::encode_authen_continue(cont);
    check(static_cast<bool>(encoded_continue), "CONTINUE encodes");
    auto parsed_continue =
        tacacs::parse_authen_continue(encoded_continue.value);
    check(
        parsed_continue && parsed_continue.value.user_msg == "s3cr3t",
        "RFC 8907 CONTINUE fields round-trip");

    tacacs::AuthorReply reply;
    reply.status = tacacs::AuthorStatus::PassAdd;
    reply.server_msg = "ok";
    reply.args = {arg("cmd", "show")};
    auto encoded_reply = tacacs::encode_author_reply(reply);
    check(static_cast<bool>(encoded_reply), "authorization REPLY encodes");
    auto parsed_reply =
        tacacs::parse_author_reply(encoded_reply.value);
    check(
        parsed_reply &&
            parsed_reply.value.status == tacacs::AuthorStatus::PassAdd &&
            parsed_reply.value.args.size() == 1,
        "authorization REPLY round-trips");

    tacacs::AuthorRequest invalid_priv;
    invalid_priv.username = "admin";
    invalid_priv.priv_lvl = 16;
    auto invalid_priv_body = tacacs::encode_author_request(invalid_priv);
    check_error(
        invalid_priv_body.status,
        tacacs::ErrorCode::InvalidPrivilege,
        "authorization header privilege is limited to 0..15");

    std::vector<std::string> duplicate_priv_args = {
        "cmd=show", "priv_lvl=5", "priv-lvl=5"};
    tacacs::AuthorRequest request;
    request.username = "admin";
    request.priv_lvl = 5;
    auto duplicate_priv_body =
        manual_author_request_body(request, duplicate_priv_args);
    auto duplicate_priv_parsed =
        tacacs::parse_author_request(duplicate_priv_body);
    check_error(
        duplicate_priv_parsed.status,
        tacacs::ErrorCode::DuplicatePrivilegeKey,
        "duplicate privilege argument is rejected");

    tacacs::AcctRequest acct;
    acct.user = "admin";
    auto encoded_acct = tacacs::encode_acct_request(acct);
    check(static_cast<bool>(encoded_acct), "accounting REQUEST encodes");
    auto parsed_acct = tacacs::parse_acct_request(encoded_acct.value);
    check(
        parsed_acct && parsed_acct.value.user == "admin",
        "accounting REQUEST round-trips");
}

void test_full_authentication_and_authorization_flow() {
    const std::uint32_t sid = 0x1234ABCDU;
    const tacacs::Bytes secret = {
        's', 'h', 'a', 'r', 'e', 'd', '-', 's', 'e', 'c', 'r', 'e', 't'};
    tacacs::PolicyStore policies = make_policy_store();
    tacacs::TacacsServer server(
        md5_callback, make_verifier(), policies, tacacs::ServerOptions{});

    tacacs::AuthenStart start;
    start.action = static_cast<std::uint8_t>(tacacs::AuthenAction::Login);
    start.priv_lvl = 5;
    start.authen_type = static_cast<std::uint8_t>(tacacs::AuthenType::Ascii);
    start.authen_service =
        static_cast<std::uint8_t>(tacacs::AuthenService::Login);
    start.user = "admin";
    start.port = "tty0";
    start.rem_addr = "10.0.0.1";
    auto start_body = tacacs::encode_authen_start(start);
    check(static_cast<bool>(start_body), "START body builds");

    auto start_packet = make_packet(
        tacacs::MessageType::Authen,
        1,
        0,
        sid,
        start_body.value,
        secret);
    auto start_result = server.process(start_packet, secret);
    check(
        start_result && start_result.replied && !start_result.accepted,
        "authentication START receives GETPASS reply");
    DecodedPacket start_reply;
    check(
        decode_packet(
            start_result.reply_packet,
            tacacs::HeaderRole::ServerReply,
            secret,
            false,
            start_reply,
            "GETPASS reply decodes"),
        "GETPASS reply decodes (detail)");
    check(start_reply.header.seq_no == 2, "server reply sequence is even");
    auto start_reply_body =
        tacacs::parse_authen_reply(start_reply.body);
    check(
        start_reply_body &&
            start_reply_body.value.status == tacacs::AuthenStatus::GetPass,
        "server requests a password");

    tacacs::AuthenContinue cont;
    cont.user_msg = "s3cr3t";
    auto cont_body = tacacs::encode_authen_continue(cont);
    check(static_cast<bool>(cont_body), "CONTINUE body builds");
    auto cont_packet = make_packet(
        tacacs::MessageType::Authen,
        3,
        0,
        sid,
        cont_body.value,
        secret);
    auto cont_result = server.process(cont_packet, secret);
    check(
        cont_result && cont_result.replied && cont_result.accepted,
        "valid credential completes authentication");
    DecodedPacket pass_reply;
    check(
        decode_packet(
            cont_result.reply_packet,
            tacacs::HeaderRole::ServerReply,
            secret,
            false,
            pass_reply,
            "authentication PASS reply decodes"),
        "authentication PASS reply decodes (detail)");
    auto pass_body = tacacs::parse_authen_reply(pass_reply.body);
    check(
        pass_body && pass_body.value.status == tacacs::AuthenStatus::Pass,
        "authentication returns PASS");
    check(pass_reply.header.seq_no == 4, "authentication reply seq advances");

    tacacs::AuthorRequest request;
    request.username = "admin";
    request.user = "admin";
    request.authen_method = 0x06;
    request.priv_lvl = 5;
    request.authen_type = static_cast<std::uint8_t>(tacacs::AuthenType::Ascii);
    request.service = 0x01;
    request.port = "tty0";
    request.rem_addr = "10.0.0.1";
    request.args = {
        arg("cmd", "show"),
        arg("cmd-arg", "ip"),
        arg("cmd-arg", "route")};
    auto request_body = tacacs::encode_author_request(request);
    check(static_cast<bool>(request_body), "authorization REQUEST encodes");
    auto request_packet = make_packet(
        tacacs::MessageType::Author,
        5,
        0,
        sid,
        request_body.value,
        secret);
    auto allowed_result = server.process(request_packet, secret);
    check(
        allowed_result && allowed_result.replied && allowed_result.accepted,
        "allowed command is authorized");
    DecodedPacket author_reply;
    check(
        decode_packet(
            allowed_result.reply_packet,
            tacacs::HeaderRole::ServerReply,
            secret,
            false,
            author_reply,
            "authorization reply decodes"),
        "authorization reply decodes (detail)");
    auto author_reply_body = tacacs::parse_author_reply(author_reply.body);
    check(
        author_reply_body &&
            author_reply_body.value.status == tacacs::AuthorStatus::PassAdd,
        "authorization returns PASS_ADD");
    check(author_reply.header.seq_no == 6, "authorization reply seq advances");

    tacacs::AuthorRequest denied = request;
    denied.args = {
        arg("cmd", "reload"),
        arg("cmd-arg", "now")};
    auto denied_body = tacacs::encode_author_request(denied);
    check(static_cast<bool>(denied_body), "denied command body encodes");
    auto denied_packet = make_packet(
        tacacs::MessageType::Author,
        7,
        0,
        sid,
        denied_body.value,
        secret);
    auto denied_result = server.process(denied_packet, secret);
    check(
        denied_result && denied_result.replied && !denied_result.accepted,
        "command outside whitelist is denied");
    DecodedPacket denied_reply;
    check(
        decode_packet(
            denied_result.reply_packet,
            tacacs::HeaderRole::ServerReply,
            secret,
            false,
            denied_reply,
            "denial reply decodes"),
        "denial reply decodes (detail)");
    auto denied_reply_body = tacacs::parse_author_reply(denied_reply.body);
    check(
        denied_reply_body &&
            denied_reply_body.value.status == tacacs::AuthorStatus::Fail,
        "unauthorized command returns FAIL");

    tacacs::AuthorRequest elevated = request;
    elevated.priv_lvl = 11;
    auto elevated_body = tacacs::encode_author_request(elevated);
    check(static_cast<bool>(elevated_body), "elevated privilege body encodes");
    auto elevated_packet = make_packet(
        tacacs::MessageType::Author,
        9,
        0,
        sid,
        elevated_body.value,
        secret);
    auto elevated_result = server.process(elevated_packet, secret);
    check(
        elevated_result && elevated_result.replied &&
            !elevated_result.accepted,
        "header priv_lvl above account maximum is denied");

    tacacs::AuthorRequest injected_priv = request;
    injected_priv.args = {
        arg("cmd", "show"),
        arg("priv_lvl", "6")};
    auto injected_body = tacacs::encode_author_request(injected_priv);
    check(static_cast<bool>(injected_body), "injected priv body encodes");
    auto injected_packet = make_packet(
        tacacs::MessageType::Author,
        11,
        0,
        sid,
        injected_body.value,
        secret);
    auto injected_result = server.process(injected_packet, secret);
    check(
        injected_result && injected_result.replied &&
            !injected_result.accepted,
        "conflicting priv_lvl argument is denied");

    tacacs::AuthorRequest risky_arg = request;
    risky_arg.args = {
        arg("cmd", "show"),
        arg("cmd-arg", "reload")};
    auto risky_body = tacacs::encode_author_request(risky_arg);
    check(static_cast<bool>(risky_body), "risky arg body encodes");
    auto risky_packet = make_packet(
        tacacs::MessageType::Author,
        13,
        0,
        sid,
        risky_body.value,
        secret);
    auto risky_result = server.process(risky_packet, secret);
    check(
        risky_result && risky_result.replied && !risky_result.accepted,
        "high-risk cmd-arg is denied");

    tacacs::AuthorRequest duplicate = request;
    duplicate.args = {
        arg("cmd", "show"),
        arg("CMD", "configure")};
    auto duplicate_body = tacacs::encode_author_request(duplicate);
    check(static_cast<bool>(duplicate_body), "duplicate cmd body encodes");
    auto duplicate_packet = make_packet(
        tacacs::MessageType::Author,
        15,
        0,
        sid,
        duplicate_body.value,
        secret);
    auto duplicate_result = server.process(duplicate_packet, secret);
    check_error(
        duplicate_result.status,
        tacacs::ErrorCode::DuplicateCommandKey,
        "duplicate cmd key is rejected before arbitration");
    check(
        !duplicate_result.replied,
        "duplicate cmd request receives no authorization reply");
}

void test_plaintext_and_secret_policy() {
    const std::uint32_t sid = 0xCAFEBABEU;
    const tacacs::Bytes secret = {'d', 'u', 'm', 'm', 'y'};
    tacacs::PolicyStore policies = make_policy_store();

    tacacs::AuthenStart start;
    start.user = "admin";
    start.priv_lvl = 5;
    auto start_body = tacacs::encode_authen_start(start);
    check(static_cast<bool>(start_body), "plaintext START body builds");
    auto plaintext_packet = make_packet(
        tacacs::MessageType::Authen,
        1,
        tacacs::kUnencryptedFlag,
        sid,
        start_body.value,
        secret);

    tacacs::TacacsServer strict(
        md5_callback, make_verifier(), policies, tacacs::ServerOptions{});
    auto rejected = strict.process(plaintext_packet, secret);
    check_error(
        rejected.status,
        tacacs::ErrorCode::PlaintextForbidden,
        "server rejects plaintext downgrade before session creation");
    check(!rejected.replied, "plaintext downgrade gets no reply");

    tacacs::ServerOptions allow_plain;
    allow_plain.header.allow_unencrypted = true;
    tacacs::TacacsServer permissive(
        md5_callback, make_verifier(), policies, allow_plain);
    auto accepted = permissive.process(plaintext_packet, secret);
    check(
        accepted && accepted.replied,
        "plaintext request is processed only under explicit policy");
    DecodedPacket decoded;
    check(
        decode_packet(
            accepted.reply_packet,
            tacacs::HeaderRole::ServerReply,
            secret,
            true,
            decoded,
            "plaintext reply decodes"),
        "plaintext reply decodes (detail)");
    check(
        (decoded.header.flags & tacacs::kUnencryptedFlag) != 0U,
        "reply mirrors the explicitly allowed plaintext mode");

    tacacs::TacacsServer secret_bound(
        md5_callback, make_verifier(), policies, tacacs::ServerOptions{});
    const std::uint32_t sid2 = 0xCAFEBABFU;
    auto first_packet = make_packet(
        tacacs::MessageType::Authen,
        1,
        0,
        sid2,
        start_body.value,
        secret);
    auto first_result = secret_bound.process(first_packet, secret);
    check(
        first_result && first_result.replied,
        "secret-binding session starts");

    tacacs::AuthenContinue cont;
    cont.user_msg = "s3cr3t";
    auto cont_body = tacacs::encode_authen_continue(cont);
    check(static_cast<bool>(cont_body), "secret test CONTINUE body builds");
    tacacs::Bytes wrong_secret = {'w', 'r', 'o', 'n', 'g'};
    auto changed_secret_packet = make_packet(
        tacacs::MessageType::Authen,
        3,
        0,
        sid2,
        cont_body.value,
        wrong_secret);
    auto changed_secret_result =
        secret_bound.process(changed_secret_packet, wrong_secret);
    check_error(
        changed_secret_result.status,
        tacacs::ErrorCode::SecretMismatch,
        "shared secret cannot change within a session");
    check(
        !changed_secret_result.replied,
        "secret mismatch gets no reply");
}

void test_sequence_and_replay_attacks() {
    const std::uint32_t sid = 0x44556677U;
    const tacacs::Bytes secret = {'s', 'e', 'c'};
    tacacs::PolicyStore policies = make_policy_store();
    tacacs::TacacsServer server(
        md5_callback, make_verifier(), policies, tacacs::ServerOptions{});

    tacacs::AuthenStart start;
    start.user = "admin";
    start.priv_lvl = 1;
    auto start_body = tacacs::encode_authen_start(start);
    check(static_cast<bool>(start_body), "sequence START body builds");

    auto wrong_parity_packet = make_packet(
        tacacs::MessageType::Authen,
        2,
        0,
        sid,
        start_body.value,
        secret);
    auto wrong_parity = server.process(wrong_parity_packet, secret);
    check_error(
        wrong_parity.status,
        tacacs::ErrorCode::InvalidSequence,
        "even client sequence is rejected before state creation");

    auto bad_start_packet = make_packet(
        tacacs::MessageType::Authen,
        3,
        0,
        0x44556678U,
        start_body.value,
        secret);
    auto bad_start = server.process(bad_start_packet, secret);
    check_error(
        bad_start.status,
        tacacs::ErrorCode::SequenceOutOfOrder,
        "session cannot start at sequence 3");

    auto first_packet = make_packet(
        tacacs::MessageType::Authen,
        1,
        0,
        sid,
        start_body.value,
        secret);
    auto first = server.process(first_packet, secret);
    check(first && first.replied, "valid session starts at sequence 1");

    auto skipped_packet = make_packet(
        tacacs::MessageType::Authen,
        5,
        0,
        sid,
        start_body.value,
        secret);
    auto skipped = server.process(skipped_packet, secret);
    check_error(
        skipped.status,
        tacacs::ErrorCode::SequenceOutOfOrder,
        "skipped client sequence step is rejected");

    auto replay_packet = make_packet(
        tacacs::MessageType::Authen,
        1,
        0,
        sid,
        start_body.value,
        secret);
    auto replay = server.process(replay_packet, secret);
    check(
        !replay &&
            (replay.status.code == tacacs::ErrorCode::SequenceOutOfOrder ||
             replay.status.code == tacacs::ErrorCode::DuplicateSession),
        "same-session replay with old sequence is rejected");
}

void test_authorization_arbiter_attacks() {
    tacacs::PolicyStore policies = make_policy_store();
    tacacs::AuthorizationArbiter arbiter(policies);

    tacacs::AuthorRequest request;
    request.username = "admin";
    request.priv_lvl = 5;
    request.args = {
        arg("cmd", "show"),
        arg("cmd-arg", "ip")};
    auto allowed = arbiter.authorize(request);
    check(allowed.allowed, "whitelisted command is allowed");

    request.args = {
        arg("cmd", "delete")};
    auto denied = arbiter.authorize(request);
    check(
        !denied.allowed &&
            denied.status.code == tacacs::ErrorCode::UnauthorizedCommand,
        "command outside whitelist is denied by arbiter");

    request.args = {
        arg("cmd", "show"),
        arg("priv_lvl", "15")};
    auto privilege = arbiter.authorize(request);
    check(
        !privilege.allowed &&
            privilege.status.code == tacacs::ErrorCode::PrivilegeExceeded,
        "injected privilege above account maximum is denied");

    request.args = {
        arg("cmd", "show"),
        arg("priv_lvl", "6")};
    auto mismatch = arbiter.authorize(request);
    check(
        !mismatch.allowed &&
            mismatch.status.code == tacacs::ErrorCode::PrivilegeMismatch,
        "injected privilege inconsistent with header is denied");

    request.args = {
        arg("cmd", "show"),
        arg("cmd-arg", "factory-reset")};
    auto blocked = arbiter.authorize(request);
    check(
        !blocked.allowed &&
            blocked.status.code ==
                tacacs::ErrorCode::BlockedCommandArgument,
        "high-risk cmd-arg is denied by arbiter");

    request.args = {
        arg("cmd", "show"),
        arg("cmd-arg", "ip"),
        arg("cmd-arg", "route")};
    auto repeated_arg = arbiter.authorize(request);
    check(
        repeated_arg.allowed,
        "repeated cmd-arg is allowed because order is significant");

    request.args = {
        arg("cmd", "show"),
        arg("cmd", "configure")};
    auto duplicate = arbiter.authorize(request);
    check(
        !duplicate.allowed &&
            duplicate.status.code ==
                tacacs::ErrorCode::DuplicateCommandKey,
        "arbiter independently rejects duplicate cmd keys");
}

void test_authorization_wire_attacks() {
    const std::uint32_t sid = 0x778899AAU;
    const tacacs::Bytes secret = {'s', 'e', 'c'};
    tacacs::PolicyStore policies = make_policy_store();
    tacacs::ServerOptions options;
    options.require_authenticated_authorization = false;
    tacacs::TacacsServer server(
        md5_callback, make_verifier(), policies, options);

    tacacs::AuthorRequest request;
    request.username = "admin";
    request.priv_lvl = 5;

    std::vector<std::string> duplicate_args = {
        "cmd=show", "cmd=reload"};
    auto duplicate_body =
        manual_author_request_body(request, duplicate_args);
    auto duplicate_packet = make_packet(
        tacacs::MessageType::Author,
        1,
        0,
        sid,
        duplicate_body,
        secret);
    auto duplicate_result = server.process(duplicate_packet, secret);
    check_error(
        duplicate_result.status,
        tacacs::ErrorCode::DuplicateCommandKey,
        "wire-level duplicate cmd is rejected");

    std::vector<std::string> control_args = {
        "cmd=show", "cmd-arg=bad\nvalue"};
    auto control_body = manual_author_request_body(request, control_args);
    auto control_packet = make_packet(
        tacacs::MessageType::Author,
        1,
        0,
        0x778899ABU,
        control_body,
        secret);
    auto control_result = server.process(control_packet, secret);
    check_error(
        control_result.status,
        tacacs::ErrorCode::ControlCharacter,
        "control characters in authorization arguments are rejected");

    auto malformed_length = duplicate_body;
    malformed_length.push_back(0x00U);
    auto malformed_packet = make_packet(
        tacacs::MessageType::Author,
        1,
        0,
        0x778899ACU,
        malformed_length,
        secret);
    auto malformed_result = server.process(malformed_packet, secret);
    check_error(
        malformed_result.status,
        tacacs::ErrorCode::LengthFieldsMismatch,
        "authorization body trailing bytes are rejected");
}

void test_policy_helpers() {
    check(
        tacacs::wildcard_match("show *", "SHOW ip route"),
        "wildcard matching is case-insensitive");
    check(
        tacacs::wildcard_match("*reload*", "system reload now"),
        "substring wildcard matches high-risk argument");
    check(
        !tacacs::wildcard_match("show", "show ip"),
        "non-wildcard pattern requires a full match");

    tacacs::PolicyStore store;
    tacacs::PrincipalPolicy invalid;
    invalid.username = "bad";
    invalid.max_priv_lvl = 16;
    auto bad_policy = store.add(invalid);
    check_error(
        bad_policy,
        tacacs::ErrorCode::InvalidPrivilege,
        "principal privilege maximum must be in 0..15");
}

}  // namespace

int main() {
    test_md5_and_crypto();
    test_header_validation();
    test_session_tracker();
    test_body_parsers_and_serializers();
    test_full_authentication_and_authorization_flow();
    test_plaintext_and_secret_policy();
    test_sequence_and_replay_attacks();
    test_authorization_arbiter_attacks();
    test_authorization_wire_attacks();
    test_policy_helpers();

    if (g_failures != 0) {
        std::cerr << g_failures << " of " << g_checks << " checks failed\n";
        return 1;
    }
    std::cout << g_checks << " checks passed\n";
    return 0;
}

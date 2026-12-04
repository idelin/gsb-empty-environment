#include "eap_noob/eap_noob.hpp"
#include "eap_noob/json.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace eap_noob;
using eap_noob::json::JsonDocument;
using eap_noob::json::JsonValue;

namespace {

int g_failures = 0;
int g_checks = 0;

void check_true(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK failed: " << expression << " at " << file << ':' << line << '\n';
    }
}

#define CHECK(condition) check_true(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                                  \
    do {                                                                            \
        auto check_actual = (actual);                                               \
        auto check_expected = (expected);                                           \
        ++g_checks;                                                                 \
        if (!(check_actual == check_expected)) {                                    \
            ++g_failures;                                                           \
            std::cerr << "CHECK_EQ failed: " #actual " != " #expected " at "         \
                      << __FILE__ << ':' << __LINE__ << '\n';                        \
        }                                                                           \
    } while (false)

bool expect_ok(const MessageResult& result, const char* stage) {
    ++g_checks;
    if (!result.ok()) {
        ++g_failures;
        std::cerr << "Expected success at " << stage << " but got code="
                  << static_cast<int>(result.status.code) << " detail="
                  << result.status.detail << '\n';
        return false;
    }
    return true;
}

bool expect_status_ok(const Status& status, const char* stage) {
    ++g_checks;
    if (!status.ok()) {
        ++g_failures;
        std::cerr << "Expected Status success at " << stage << " code="
                  << static_cast<int>(status.code) << " detail=" << status.detail
                  << '\n';
        return false;
    }
    return true;
}

std::string hex_encode(const Bytes& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(bytes.size() * 2);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[i * 2] = digits[bytes[i] >> 4];
        result[i * 2 + 1] = digits[bytes[i] & 0x0f];
    }
    return result;
}

JsonDocument parse_response(const MessageResult& result) {
    Result<JsonDocument> parsed = JsonDocument::parse(result.response_json);
    CHECK(parsed.ok());
    return std::move(parsed.value);
}

std::string response_string(const MessageResult& result, const std::string& key) {
    JsonDocument document = parse_response(result);
    const auto* value = document.root().find(key);
    return value && value->isString() ? value->string() : std::string{};
}

struct TestFlow {
    ServerConfig config;
    std::string realm = "eap-noob.arpa";
    std::string dirp = "3";
    Bytes noob;
    std::string noob_b64;
    std::string peer_public_json =
        R"({"kty":"OKP","crv":"X25519","x":"PPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPP"})";
    Bytes peer_nonce;
    Bytes reconnect_peer_nonce;
    std::string pid;

    explicit TestFlow(TypeNumbering profile = TypeNumbering::GatewayStage) {
        config.type_numbering = profile;
        config.realm = realm;
        config.supported_directions = 3;
        config.server_nonce = Bytes(32, 0x11);
        config.server_reconnect_nonce = Bytes(32, 0x22);
        config.server_info_raw_json =
            R"({"name":"test-gateway","ServerUrl":"https://gw.test/eap-noob/oob"})";
        config.server_public_raw_json =
            R"({"kty":"OKP","crv":"X25519","x":"SSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSSS"})";
        config.server_reconnect_public_raw_json =
            R"({"kty":"OKP","crv":"X25519","x":"RRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRRR"})";
        config.ecdh = [](const KeyExchangeRequest& request) -> Result<Bytes> {
            if (request.peer_nonce.size() != 32 || request.server_nonce.size() != 32) {
                Result<Bytes> bad;
                bad.status = Status::failure(ErrorCode::InvalidLength,
                                             "ECDH request nonce has wrong length");
                return bad;
            }
            Result<Bytes> good;
            good.value = Bytes(32, 0x42);
            good.status = Status::success();
            return good;
        };
        noob.resize(16);
        for (std::size_t i = 0; i < noob.size(); ++i) noob[i] = static_cast<std::uint8_t>(i + 1);
        noob_b64 = base64UrlEncode(noob);
        peer_nonce = Bytes(32, 0x33);
        reconnect_peer_nonce = Bytes(32, 0x44);
    }

    static std::string quote(const std::string& value) {
        return json::quoteJsonString(value);
    }

    std::string type1() const {
        return "{\"Type\":1,\"PeerState\":0,\"Realm\":" + quote(realm) + "}";
    }

    std::string extract_pid(const MessageResult& result) const {
        return response_string(result, "PeerId");
    }

    std::string type2(const std::string& peer_id) const {
        return "{\"Type\":2,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) +
               ",\"Verp\":1,\"Cryptosuitep\":2,\"Dirp\":" + dirp +
               ",\"PeerInfo\":{\"device\":\"iot-gateway-test\",\"model\":\"embodied\"}" +
               ",\"PKp\":" + peer_public_json +
               ",\"Np\":" + quote(base64UrlEncode(peer_nonce)) + "}";
    }

    std::string type2_rfc_negotiation(const std::string& peer_id) const {
        return "{\"Type\":2,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) +
               ",\"Verp\":1,\"Cryptosuitep\":2,\"Dirp\":3" +
               ",\"PeerInfo\":{\"device\":\"iot-gateway-test\"}}";
    }

    std::string type3_key_exchange(const std::string& peer_id) const {
        return "{\"Type\":3,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) +
               ",\"PKp\":" + peer_public_json +
               ",\"Np\":" + quote(base64UrlEncode(peer_nonce)) + "}";
    }

    std::string waiting_probe(const std::string& peer_id) const {
        return "{\"Type\":3,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) + ",\"PeerState\":1}";
    }

    std::string rfc_waiting_probe(const std::string& peer_id) const {
        return "{\"Type\":4,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) + ",\"PeerState\":1}";
    }

    OobMessage oob_for(const ServerSession& session, int reported_dir,
                       int hoob_direction) const {
        CanonicalTranscript transcript = session.transcript();
        transcript.direction_first = hoob_direction;
        transcript.noob_raw = quote(noob_b64);
        const Bytes hoob = computeHoob(transcript);
        OobMessage message;
        message.peer_id = pid;
        message.noob_base64url = noob_b64;
        message.hoob_base64url = base64UrlEncode(hoob);
        message.direction = reported_dir;
        return message;
    }

    std::string completion_payload(int type, const std::string& peer_id,
                                   const ServerSession& session,
                                   const std::string& mac_override = "") const {
        const std::string noob_id = base64UrlEncode(computeNoobId(noob));
        std::string mac_b64 = mac_override;
        if (mac_b64.empty()) {
            Result<Bytes> mac = session.computeExpectedMacp();
            if (mac.ok()) mac_b64 = base64UrlEncode(mac.value);
        }
        return "{\"Type\":" + std::to_string(type) +
               ",\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) +
               ",\"NoobId\":" + quote(noob_id) +
               ",\"MACp\":" + quote(mac_b64) + "}";
    }

    std::string reconnect_negotiation(const std::string& peer_id, int suite) const {
        return "{\"Type\":5,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) + ",\"PeerState\":3" +
               ",\"Verp\":1,\"Cryptosuitep\":" + std::to_string(suite) +
               ",\"Dirp\":3,\"PeerInfo\":{\"reconnect\":\"true\"}}";
    }

    std::string reconnect_key_exchange(const std::string& peer_id) const {
        return "{\"Type\":6,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) +
               ",\"PKp2\":" + peer_public_json +
               ",\"Np2\":" + quote(base64UrlEncode(reconnect_peer_nonce)) + "}";
    }

    std::string reconnect_completion(const std::string& peer_id,
                                    const ServerSession& session,
                                    const std::string& mac_override = "") const {
        std::string mac_b64 = mac_override;
        if (mac_b64.empty()) {
            Result<Bytes> mac = session.computeExpectedReconnectMacp();
            if (mac.ok()) mac_b64 = base64UrlEncode(mac.value);
        }
        return "{\"Type\":7,\"PeerId\":" + quote(peer_id) +
               ",\"Realm\":" + quote(realm) +
               ",\"MACp2\":" + quote(mac_b64) + "}";
    }
};

bool drive_to_waiting(TestFlow& flow, ServerSession& session) {
    MessageResult r1 = session.handleJson(flow.type1());
    if (!expect_ok(r1, "Type=1")) return false;
    flow.pid = flow.extract_pid(r1);
    if (flow.pid.empty()) {
        std::cerr << "Type=1 response did not contain PeerId\n";
        ++g_failures;
        return false;
    }
    MessageResult r2 = session.handleJson(flow.type2(flow.pid));
    if (!expect_ok(r2, "Type=2")) return false;
    MessageResult r3 = session.handleJson(flow.waiting_probe(flow.pid));
    if (!expect_ok(r3, "Type=3")) return false;
    return true;
}

void test_crypto_known_vectors() {
    CHECK_EQ(hex_encode(sha256(Bytes{})),
             std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(hex_encode(sha256(std::string_view("abc"))),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const Bytes hmac_key(20, 0x0b);
    const Bytes hmac_message{'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
    CHECK_EQ(hex_encode(hmacSha256(hmac_key, hmac_message)),
             std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));

    const Bytes zero_16(16, 0);
    CHECK_EQ(base64UrlEncode(zero_16), std::string(22, 'A'));
    Result<Bytes> decoded = base64UrlDecode("AAECAwQFBgcICQoLDA0ODw");
    CHECK(decoded.ok());
    Bytes expected_zero_based_noob(16);
    for (std::size_t i = 0; i < expected_zero_based_noob.size(); ++i) {
        expected_zero_based_noob[i] = static_cast<std::uint8_t>(i);
    }
    CHECK_EQ(decoded.value, expected_zero_based_noob);
    CHECK(!base64UrlDecode("not base64!").ok());

    CanonicalTranscript canonical;
    canonical.direction_first = 1;
    canonical.vers_raw = "[1]";
    canonical.verp_raw = "1";
    canonical.peer_id_raw = "\"peer-123\"";
    canonical.cryptosuites_raw = "[1,2]";
    canonical.dirs_raw = "3";
    canonical.server_info_raw = "{\"name\":\"s\"}";
    canonical.cryptosuitep_raw = "2";
    canonical.dirp_raw = "3";
    canonical.nai_raw = "\"peer-123@eap-noob.arpa\"";
    canonical.peer_info_raw = "{\"model\":\"x\"}";
    canonical.keying_mode_raw = "0";
    canonical.public_server_raw = "{\"kty\":\"OKP\"}";
    canonical.nonce_server_raw = "\"Ns\"";
    canonical.public_peer_raw = "{\"kty\":\"EC\"}";
    canonical.nonce_peer_raw = "\"Np\"";
    canonical.noob_raw = "\"Noob\"";
    const std::string expected_array =
        "[1,[1],1,\"peer-123\",[1,2],3,{\"name\":\"s\"},2,3,"
        "\"peer-123@eap-noob.arpa\",{\"model\":\"x\"},0,"
        "{\"kty\":\"OKP\"},\"Ns\",{\"kty\":\"EC\"},\"Np\",\"Noob\"]";
    CHECK_EQ(canonicalJsonArray(canonical), expected_array);
    CHECK_EQ(hex_encode(computeHoob(canonical)),
             std::string("4abe32bc59d7bf24328960d582795b26"));
    CHECK_EQ(hex_encode(computeMac(Bytes{'k', 'e', 'y'}, canonical)),
             std::string("49ea7eca94319a0a31a3f7cde4f3ccc2b4eb7b788334abb82a9ee0c5c655d01c"));

    Result<KeyMaterial> keys = deriveKeyMaterial(Bytes(32, 0x42), canonical, 2);
    CHECK(keys.ok());
    CHECK_EQ(keys.value.msk.size(), 64U);
    CHECK_EQ(keys.value.emsk.size(), 64U);
    CHECK_EQ(keys.value.amsk.size(), 64U);
    CHECK_EQ(keys.value.method_id.size(), 32U);
    CHECK_EQ(keys.value.kms.size(), 32U);
    CHECK_EQ(keys.value.kmp.size(), 32U);
    CHECK_EQ(keys.value.kz.size(), 32U);
    CHECK(!constantTimeEqual(keys.value.kms, keys.value.kmp));
}

void test_first_oob_completion() {
    TestFlow flow;
    ServerSession session(flow.config);
    CHECK(drive_to_waiting(flow, session));

    OobMessage oob = flow.oob_for(session, 1, 1);
    CHECK(expect_status_ok(session.submitOob(oob), "submit valid OOB"));

    MessageResult completion =
        session.handleJson(flow.completion_payload(4, flow.pid, session));
    if (!expect_ok(completion, "Type=4 first completion")) return;
    CHECK(completion.authenticated);
    CHECK_EQ(completion.status.code, ErrorCode::Ok);
    CHECK_EQ(completion.association.state, PeerState::Registered);
    CHECK_EQ(completion.association.peer_id, flow.pid);
    CHECK_EQ(completion.association.realm, std::string("eap-noob.arpa"));
    CHECK_EQ(completion.association.cryptosuite, 2);
    CHECK_EQ(completion.keys.kz.size(), 32U);
    CHECK_EQ(completion.keys.kms.size(), 32U);
    CHECK_EQ(completion.keys.kmp.size(), 32U);

    Result<Bytes> expected_macs = session.computeExpectedMacs();
    CHECK(expected_macs.ok());
    CHECK_EQ(response_string(completion, "MACs"),
             base64UrlEncode(expected_macs.value));
    JsonDocument completion_document = parse_response(completion);
    const JsonValue* authenticated = completion_document.root().find("Authenticated");
    CHECK(authenticated && authenticated->isBoolean() && authenticated->boolean());
}

void test_rfc9140_actual_type_flow() {
    TestFlow flow(TypeNumbering::Rfc9140);
    ServerSession session(flow.config);

    MessageResult r1 = session.handleJson(flow.type1());
    if (!expect_ok(r1, "RFC Type=1")) return;
    flow.pid = flow.extract_pid(r1);

    MessageResult r2 = session.handleJson(flow.type2_rfc_negotiation(flow.pid));
    if (!expect_ok(r2, "RFC Type=2")) return;
    MessageResult r3 = session.handleJson(flow.type3_key_exchange(flow.pid));
    if (!expect_ok(r3, "RFC Type=3")) return;
    MessageResult r4 = session.handleJson(flow.rfc_waiting_probe(flow.pid));
    if (!expect_ok(r4, "RFC Type=4")) return;

    OobMessage oob = flow.oob_for(session, 1, 1);
    CHECK(expect_status_ok(session.submitOob(oob), "RFC OOB"));

    const std::string noob_id = base64UrlEncode(computeNoobId(flow.noob));
    const std::string type5 =
        "{\"Type\":5,\"PeerId\":" + TestFlow::quote(flow.pid) +
        ",\"Realm\":" + TestFlow::quote(flow.realm) +
        ",\"NoobId\":" + TestFlow::quote(noob_id) + "}";
    MessageResult r5 = session.handleJson(type5);
    if (!expect_ok(r5, "RFC Type=5")) return;

    MessageResult r6 =
        session.handleJson(flow.completion_payload(6, flow.pid, session));
    expect_ok(r6, "RFC Type=6 MACp");
    CHECK(r6.authenticated);
}

void test_reconnect_authentication() {
    TestFlow first_flow;
    ServerSession first(first_flow.config);
    CHECK(drive_to_waiting(first_flow, first));
    CHECK(expect_status_ok(first.submitOob(first_flow.oob_for(first, 1, 1)),
                           "first OOB"));
    MessageResult completed =
        first.handleJson(first_flow.completion_payload(4, first_flow.pid, first));
    if (!expect_ok(completed, "initial completion for reconnect test")) return;
    PersistentAssociation association = completed.association;

    TestFlow reconnect_flow;
    ServerSession reconnect(reconnect_flow.config, association);

    MessageResult r5 = reconnect.handleJson(
        reconnect_flow.reconnect_negotiation(association.peer_id, 2));
    if (!expect_ok(r5, "reconnect Type=5")) return;
    JsonDocument r5_document = parse_response(r5);
    const JsonValue* keying_mode = r5_document.root().find("KeyingMode");
    CHECK(keying_mode && keying_mode->isInteger() && keying_mode->integer() == 2);

    MessageResult r6 = reconnect.handleJson(
        reconnect_flow.reconnect_key_exchange(association.peer_id));
    if (!expect_ok(r6, "reconnect Type=6")) return;

    MessageResult r7 = reconnect.handleJson(
        reconnect_flow.reconnect_completion(association.peer_id, reconnect));
    if (!expect_ok(r7, "reconnect Type=7")) return;
    CHECK(r7.authenticated);
    CHECK_EQ(r7.association.state, PeerState::Registered);
    CHECK_EQ(r7.association.peer_id, association.peer_id);
    CHECK(r7.association.kz != association.kz);

    Result<Bytes> expected_macs2 = reconnect.computeExpectedReconnectMacs();
    CHECK(expected_macs2.ok());
    CHECK_EQ(response_string(r7, "MACs2"), base64UrlEncode(expected_macs2.value));

    MessageResult replay = reconnect.handleJson(
        reconnect_flow.reconnect_completion(association.peer_id, reconnect));
    CHECK(!replay.ok());
    CHECK_EQ(replay.status.code, ErrorCode::UnexpectedStage);

    AssociationRegistry registry;
    CHECK(registry.put(r7.association));
    CHECK(registry.find(association.peer_id) != nullptr);
    CHECK_EQ(registry.size(), 1U);
    CHECK(registry.erase(association.peer_id));
    CHECK_EQ(registry.size(), 0U);
}

void test_direction_forgery_and_policy() {
    TestFlow flow;
    ServerSession session(flow.config);
    CHECK(drive_to_waiting(flow, session));

    OobMessage forged = flow.oob_for(session, 2, 1);
    Status rejected = session.submitOob(forged);
    CHECK(!rejected.ok());
    CHECK_EQ(rejected.code, ErrorCode::OobVerificationFailed);

    Result<OobMessage> bad_dir = OobMessage::fromJson(
        "{\"PeerId\":\"peer\",\"Noob\":\"AAECAwQFBgcICQoLDA0ODw\","
        "\"Hoob\":\"AAAAAAAAAAAAAAAAAAAAAAAAAA\",\"Dir\":3}");
    CHECK(!bad_dir.ok());
    CHECK_EQ(bad_dir.status.code, ErrorCode::DirectionViolation);

    Result<OobMessage> short_noob = OobMessage::fromJson(
        "{\"PeerId\":\"peer\",\"Noob\":\"AA\",\"Hoob\":\"AAAAAAAAAAAAAAAAAAAAAAAAAA\","
        "\"Dir\":1}");
    CHECK(!short_noob.ok());
    CHECK_EQ(short_noob.status.code, ErrorCode::InvalidLength);

    TestFlow strict_flow;
    strict_flow.config.supported_directions = 1;
    strict_flow.dirp = "1";
    ServerSession strict_session(strict_flow.config);
    CHECK(drive_to_waiting(strict_flow, strict_session));
    OobMessage outside_policy = strict_flow.oob_for(strict_session, 2, 1);
    Status policy = strict_session.submitOob(outside_policy);
    CHECK(!policy.ok());
    CHECK_EQ(policy.code, ErrorCode::DirectionViolation);

    TestFlow url_flow;
    ServerSession url_session(url_flow.config);
    CHECK(drive_to_waiting(url_flow, url_session));
    OobMessage url_oob = url_flow.oob_for(url_session, 1, 1);
    const std::string url =
        "https://gateway.test/eap-noob/oob?P=" + url_oob.peer_id +
        "&N=" + url_oob.noob_base64url + "&H=" + url_oob.hoob_base64url;
    CHECK(expect_status_ok(url_session.submitOobUrl(url), "OOB URL"));
}

void test_identity_and_realm_mismatch() {
    TestFlow flow;
    ServerSession first(flow.config);
    CHECK(drive_to_waiting(flow, first));
    CHECK(expect_status_ok(first.submitOob(flow.oob_for(first, 1, 1)), "OOB"));
    MessageResult completed =
        first.handleJson(flow.completion_payload(4, flow.pid, first));
    if (!expect_ok(completed, "completion")) return;
    PersistentAssociation association = completed.association;

    TestFlow mismatch_flow;
    ServerSession wrong_peer(mismatch_flow.config, association);
    MessageResult wrong_peer_result = wrong_peer.handleJson(
        mismatch_flow.reconnect_negotiation("different-peer-id", 2));
    CHECK(!wrong_peer_result.ok());
    CHECK_EQ(wrong_peer_result.status.code, ErrorCode::PeerIdMismatch);

    TestFlow realm_flow;
    realm_flow.realm = "attacker.example";
    ServerSession wrong_realm(realm_flow.config, association);
    MessageResult wrong_realm_result = wrong_realm.handleJson(
        realm_flow.reconnect_negotiation(association.peer_id, 2));
    CHECK(!wrong_realm_result.ok());
    CHECK_EQ(wrong_realm_result.status.code, ErrorCode::RealmMismatch);

    TestFlow cross_flow;
    ServerSession cross(cross_flow.config);
    MessageResult jump = cross.handleJson(
        cross_flow.completion_payload(4, "unknown", cross));
    CHECK(!jump.ok());
    CHECK_EQ(jump.status.code, ErrorCode::UnexpectedStage);
}

void test_suite_downgrade_blocked() {
    TestFlow flow;
    ServerSession first(flow.config);
    CHECK(drive_to_waiting(flow, first));
    CHECK(expect_status_ok(first.submitOob(flow.oob_for(first, 1, 1)), "OOB"));
    MessageResult completed =
        first.handleJson(flow.completion_payload(4, flow.pid, first));
    if (!expect_ok(completed, "completion")) return;

    TestFlow downgrade_flow;
    ServerSession downgrade(downgrade_flow.config, completed.association);
    MessageResult result = downgrade.handleJson(
        downgrade_flow.reconnect_negotiation(completed.association.peer_id, 1));
    CHECK(!result.ok());
    CHECK_EQ(result.status.code, ErrorCode::SuiteDowngrade);

    TestFlow same_flow;
    ServerSession same_suite(same_flow.config, completed.association);
    MessageResult accepted = same_suite.handleJson(
        same_flow.reconnect_negotiation(completed.association.peer_id, 2));
    expect_ok(accepted, "same-suite reconnect negotiation");
}

void test_mac_failure_and_json_validation() {
    TestFlow flow;
    ServerSession session(flow.config);
    CHECK(drive_to_waiting(flow, session));
    CHECK(expect_status_ok(session.submitOob(flow.oob_for(session, 1, 1)), "OOB"));
    const std::string wrong_mac = base64UrlEncode(Bytes(32, 0x00));
    MessageResult bad_mac =
        session.handleJson(flow.completion_payload(4, flow.pid, session, wrong_mac));
    CHECK(!bad_mac.ok());
    CHECK_EQ(bad_mac.status.code, ErrorCode::MacVerificationFailed);

    ServerSession early_wait_session(flow.config);
    MessageResult early_type3 = early_wait_session.handleJson(
        "{\"Type\":3,\"PeerId\":\"x\",\"Realm\":\"eap-noob.arpa\",\"PeerState\":1}");
    CHECK(!early_type3.ok());
    CHECK_EQ(early_type3.status.code, ErrorCode::UnexpectedStage);

    ServerSession fresh(flow.config);
    MessageResult missing_realm =
        fresh.handleJson("{\"Type\":1,\"PeerState\":0}");
    CHECK(!missing_realm.ok());
    CHECK_EQ(missing_realm.status.code, ErrorCode::MissingField);

    MessageResult duplicate_field = fresh.handleJson(
        "{\"Type\":1,\"Type\":1,\"PeerState\":0,\"Realm\":\"eap-noob.arpa\"}");
    CHECK(!duplicate_field.ok());
    CHECK_EQ(duplicate_field.status.code, ErrorCode::DuplicateField);

    MessageResult invalid_json = fresh.handleJson("{not-json");
    CHECK(!invalid_json.ok());
    CHECK_EQ(invalid_json.status.code, ErrorCode::InvalidJson);

    MessageResult bad_type = fresh.handleJson(
        "{\"Type\":99,\"Realm\":\"eap-noob.arpa\"}");
    CHECK(!bad_type.ok());
    CHECK_EQ(bad_type.status.code, ErrorCode::InvalidType);

    Result<JsonDocument> parsed = JsonDocument::parse(
        "{\"ServerInfo\":{\"name\":\"gateway\",\"url\":\"https://example\"}}");
    CHECK(parsed.ok());
    const JsonValue* info = parsed.value.root().find("ServerInfo");
    CHECK(info && info->isObject());
    CHECK_EQ(info->raw(),
             std::string("{\"name\":\"gateway\",\"url\":\"https://example\"}"));
}

void test_out_of_order_reconnect_stages() {
    TestFlow flow;
    PersistentAssociation association;
    association.peer_id = "persistent-peer";
    association.realm = "eap-noob.arpa";
    association.cryptosuite = 2;
    association.suite_rank = cryptosuiteRank(2);
    association.kz = Bytes(32, 0x77);
    association.state = PeerState::Registered;

    ServerSession session(flow.config, association);
    MessageResult type6_before_type5 = session.handleJson(
        flow.reconnect_key_exchange(association.peer_id));
    CHECK(!type6_before_type5.ok());
    CHECK_EQ(type6_before_type5.status.code, ErrorCode::UnexpectedStage);

    MessageResult type7_before_type6 = session.handleJson(
        flow.reconnect_completion(association.peer_id, session));
    CHECK(!type7_before_type6.ok());
    CHECK_EQ(type7_before_type6.status.code, ErrorCode::UnexpectedStage);
}

}  // namespace

int main() {
    test_crypto_known_vectors();
    test_first_oob_completion();
    test_rfc9140_actual_type_flow();
    test_reconnect_authentication();
    test_direction_forgery_and_policy();
    test_identity_and_realm_mismatch();
    test_suite_downgrade_blocked();
    test_mac_failure_and_json_validation();
    test_out_of_order_reconnect_stages();

    std::cout << "EAP-NOOB tests: " << g_checks << " checks, " << g_failures
              << " failures\n";
    return g_failures == 0 ? 0 : 1;
}

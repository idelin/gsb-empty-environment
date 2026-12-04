#include "eap_noob/eap_noob.hpp"
#include "eap_noob/json.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <map>
#include <sstream>
#include <utility>

namespace eap_noob {

namespace {

using json::JsonDocument;
using json::JsonValue;

std::string intArrayRaw(const std::vector<int>& values) {
    std::string result = "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) result.push_back(',');
        result += std::to_string(values[i]);
    }
    result.push_back(']');
    return result;
}

std::string plainJsonString(const std::string& raw_token) {
    Result<JsonDocument> document = JsonDocument::parse(raw_token, 8);
    if (document.ok() && document.value.root().isString()) {
        return document.value.root().string();
    }
    if (raw_token.size() >= 2 && raw_token.front() == '"' && raw_token.back() == '"') {
        return raw_token.substr(1, raw_token.size() - 2);
    }
    return raw_token;
}

Result<Bytes> decodedBase64JsonToken(const std::string& raw_token) {
    return base64UrlDecode(plainJsonString(raw_token));
}

int rawInteger(const std::string& raw_token, int fallback = 0) {
    int value = fallback;
    auto [ptr, ec] = std::from_chars(raw_token.data(),
                                     raw_token.data() + raw_token.size(), value);
    if (ec != std::errc() || ptr != raw_token.data() + raw_token.size()) {
        return fallback;
    }
    return value;
}

void appendBe32(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 24) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
    output.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

void appendLengthPrefixed(Bytes& output, const Bytes& value) {
    appendBe32(output, static_cast<std::uint32_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

Bytes oneStepHashKdf(const Bytes& shared_secret, const Bytes& fixed_info,
                    std::size_t output_length) {
    Bytes derived;
    derived.reserve(output_length + 32);
    std::uint32_t counter = 1;
    while (derived.size() < output_length) {
        Bytes input;
        input.reserve(4 + shared_secret.size() + fixed_info.size());
        appendBe32(input, counter);
        input.insert(input.end(), shared_secret.begin(), shared_secret.end());
        input.insert(input.end(), fixed_info.begin(), fixed_info.end());
        Bytes block = sha256(input);
        derived.insert(derived.end(), block.begin(), block.end());
        ++counter;
    }
    derived.resize(output_length);
    return derived;
}

Bytes buildFixedInfo(const CanonicalTranscript& transcript, int suite,
                    int keying_mode) {
    Bytes algorithm;
    const std::string algorithm_id =
        "EAP-NOOB-SHA256-CONCAT-KDF-SUITE-" + std::to_string(suite) +
        "-MODE-" + std::to_string(keying_mode);
    algorithm.assign(algorithm_id.data(), algorithm_id.data() + algorithm_id.size());

    Result<Bytes> party_u = decodedBase64JsonToken(transcript.nonce_server_raw);
    Result<Bytes> party_v = decodedBase64JsonToken(transcript.nonce_peer_raw);
    Bytes party_u_bytes = party_u.ok() ? party_u.value : Bytes{};
    Bytes party_v_bytes = party_v.ok() ? party_v.value : Bytes{};

    Bytes supp_public;
    appendBe32(supp_public, 320);
    Bytes supp_private{};

    Bytes fixed;
    appendLengthPrefixed(fixed, algorithm);
    appendLengthPrefixed(fixed, party_u_bytes);
    appendLengthPrefixed(fixed, party_v_bytes);
    appendLengthPrefixed(fixed, supp_public);
    appendLengthPrefixed(fixed, supp_private);
    return fixed;
}

std::string percentDecode(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '%' && i + 2 < value.size()) {
            auto hex_value = [](char ch) -> int {
                if (ch >= '0' && ch <= '9') return ch - '0';
                if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                return -1;
            };
            int high = hex_value(value[i + 1]);
            int low = hex_value(value[i + 2]);
            if (high >= 0 && low >= 0) {
                result.push_back(static_cast<char>((high << 4) | low));
                i += 2;
                continue;
            }
        }
        result.push_back(value[i] == '+' ? ' ' : value[i]);
    }
    return result;
}

bool validPeerId(const std::string& peer_id) {
    if (peer_id.empty() || peer_id.size() > 128) return false;
    return std::all_of(peer_id.begin(), peer_id.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '.' || ch == '_' || ch == '-';
    });
}

}  // namespace

std::string canonicalJsonArray(const CanonicalTranscript& t) {
    std::string result;
    result.reserve(1024);
    result.push_back('[');
    auto add_raw = [&](const std::string& token, bool first = false) {
        if (!first) result.push_back(',');
        result += token;
    };
    add_raw(std::to_string(t.direction_first), true);
    add_raw(t.vers_raw);
    add_raw(t.verp_raw);
    add_raw(t.peer_id_raw);
    add_raw(t.cryptosuites_raw);
    add_raw(t.dirs_raw);
    add_raw(t.server_info_raw);
    add_raw(t.cryptosuitep_raw);
    add_raw(t.dirp_raw);
    add_raw(t.nai_raw);
    add_raw(t.peer_info_raw);
    add_raw(t.keying_mode_raw);
    add_raw(t.public_server_raw);
    add_raw(t.nonce_server_raw);
    add_raw(t.public_peer_raw);
    add_raw(t.nonce_peer_raw);
    add_raw(t.noob_raw);
    result.push_back(']');
    return result;
}

Bytes computeHoob(const CanonicalTranscript& transcript) {
    const std::string canonical = canonicalJsonArray(transcript);
    Bytes digest = sha256(canonical);
    digest.resize(16);
    return digest;
}

Bytes computeNoobId(const Bytes& noob) {
    const std::string label = "NoobId";
    Bytes input;
    input.reserve(label.size() + noob.size());
    input.insert(input.end(), label.data(), label.data() + label.size());
    input.insert(input.end(), noob.begin(), noob.end());
    Bytes digest = sha256(input);
    digest.resize(16);
    return digest;
}

Bytes computeMac(const Bytes& key, const CanonicalTranscript& transcript) {
    const std::string canonical = canonicalJsonArray(transcript);
    return hmacSha256(key, Bytes(canonical.begin(), canonical.end()));
}

Result<KeyMaterial> deriveKeyMaterial(const Bytes& shared_secret,
                                     const CanonicalTranscript& transcript,
                                     int cryptosuite) {
    Result<KeyMaterial> result;
    if (shared_secret.empty()) {
        result.status = Status::failure(ErrorCode::KeyExchangeFailed,
                                        "ECDH callback returned an empty shared secret");
        return result;
    }
    const int keying_mode = rawInteger(transcript.keying_mode_raw, 0);
    const Bytes fixed_info = buildFixedInfo(transcript, cryptosuite, keying_mode);
    Bytes all = oneStepHashKdf(shared_secret, fixed_info, 320);
    KeyMaterial keys;
    auto slice = [&](std::size_t offset, std::size_t length) {
        return Bytes(all.begin() + static_cast<std::ptrdiff_t>(offset),
                     all.begin() + static_cast<std::ptrdiff_t>(offset + length));
    };
    keys.msk = slice(0, 64);
    keys.emsk = slice(64, 64);
    keys.amsk = slice(128, 64);
    keys.method_id = slice(192, 32);
    keys.kms = slice(224, 32);
    keys.kmp = slice(256, 32);
    keys.kz = slice(288, 32);
    const std::string canonical = canonicalJsonArray(transcript);
    keys.transcript.assign(canonical.begin(), canonical.end());
    result.value = std::move(keys);
    result.status = Status::success();
    return result;
}

bool verifyTruncatedTag(const Bytes& expected,
                        std::string_view received_base64url,
                        std::size_t truncated_length) {
    Result<Bytes> received = base64UrlDecode(received_base64url);
    if (!received.ok() || received.value.size() != truncated_length) return false;
    if (expected.size() < truncated_length) return false;
    Bytes prefix(expected.begin(), expected.begin() + truncated_length);
    return constantTimeEqual(prefix, received.value);
}

Result<OobMessage> OobMessage::fromJson(const std::string& json) {
    Result<JsonDocument> parsed = JsonDocument::parse(json);
    if (!parsed.ok()) {
        Result<OobMessage> result;
        result.status = parsed.status;
        return result;
    }
    const JsonValue& root = parsed.value.root();
    if (!root.isObject()) {
        return {Status::failure(ErrorCode::InvalidJson, "OOB payload must be a JSON object"), {}};
    }
    const JsonValue* peer_id = root.find("PeerId");
    const JsonValue* noob = root.find("Noob");
    const JsonValue* hoob = root.find("Hoob");
    const JsonValue* direction = root.find("Dir");
    if (!peer_id || !noob || !hoob || !direction) {
        return {Status::failure(ErrorCode::MissingField,
                                "OOB payload requires PeerId, Noob, Hoob and Dir"), {}};
    }
    if (!peer_id->isString() || !noob->isString() || !hoob->isString() ||
        !direction->isInteger()) {
        return {Status::failure(ErrorCode::InvalidField, "OOB field has an invalid type"), {}};
    }
    OobMessage message;
    message.peer_id = peer_id->string();
    message.noob_base64url = noob->string();
    message.hoob_base64url = hoob->string();
    message.direction = static_cast<int>(direction->integer());
    if (!validPeerId(message.peer_id)) {
        return {Status::failure(ErrorCode::InvalidField, "invalid OOB PeerId"), {}};
    }
    if (message.direction != 1 && message.direction != 2) {
        return {Status::failure(ErrorCode::DirectionViolation,
                                "Dir must be 1 (peer-to-server) or 2 (server-to-peer)"), {}};
    }
    Result<Bytes> noob_bytes = base64UrlDecode(message.noob_base64url);
    Result<Bytes> hoob_bytes = base64UrlDecode(message.hoob_base64url);
    if (!noob_bytes.ok() || noob_bytes.value.size() != 16 ||
        !hoob_bytes.ok() || hoob_bytes.value.size() != 16) {
        return {Status::failure(ErrorCode::InvalidLength,
                                "Noob and Hoob must be base64url-encoded 16-byte values"), {}};
    }
    return {Status::success(), std::move(message)};
}

Result<OobMessage> OobMessage::fromUrlQuery(const std::string& url_or_query) {
    std::string query = url_or_query;
    std::size_t question = query.find('?');
    if (question != std::string::npos) query = query.substr(question + 1);
    std::size_t fragment = query.find('#');
    if (fragment != std::string::npos) query.resize(fragment);

    std::map<std::string, std::string> parameters;
    std::stringstream stream(query);
    std::string pair;
    while (std::getline(stream, pair, '&')) {
        if (pair.empty()) continue;
        std::size_t equals = pair.find('=');
        std::string key = percentDecode(equals == std::string::npos ? pair : pair.substr(0, equals));
        std::string value = equals == std::string::npos ? std::string{} :
                            percentDecode(pair.substr(equals + 1));
        if (parameters.count(key) != 0) {
            return {Status::failure(ErrorCode::DuplicateField,
                                     "duplicate OOB URL parameter: " + key), {}};
        }
        parameters.emplace(std::move(key), std::move(value));
    }

    auto first = [&](std::initializer_list<const char*> names) -> const std::string* {
        for (const char* name : names) {
            auto found = parameters.find(name);
            if (found != parameters.end()) return &found->second;
        }
        return nullptr;
    };
    const std::string* peer_id = first({"P", "PeerId"});
    const std::string* noob = first({"N", "Noob"});
    const std::string* hoob = first({"H", "Hoob"});
    if (!peer_id || !noob || !hoob) {
        return {Status::failure(ErrorCode::MissingField,
                                "OOB URL requires P/PeerId, N/Noob and H/Hoob"), {}};
    }
    std::string json = "{\"PeerId\":" + json::quoteJsonString(*peer_id) +
                       ",\"Noob\":" + json::quoteJsonString(*noob) +
                       ",\"Hoob\":" + json::quoteJsonString(*hoob) +
                       ",\"Dir\":1}";
    return fromJson(json);
}

bool AssociationRegistry::put(PersistentAssociation association) {
    for (auto& existing : associations_) {
        if (existing.peer_id == association.peer_id) {
            existing = std::move(association);
            return true;
        }
    }
    associations_.push_back(std::move(association));
    return true;
}

const PersistentAssociation* AssociationRegistry::find(const std::string& peer_id) const {
    for (const auto& association : associations_) {
        if (association.peer_id == peer_id) return &association;
    }
    return nullptr;
}

bool AssociationRegistry::erase(const std::string& peer_id) {
    auto before = associations_.size();
    associations_.erase(std::remove_if(associations_.begin(), associations_.end(),
                                       [&](const PersistentAssociation& association) {
                                           return association.peer_id == peer_id;
                                       }),
                        associations_.end());
    return associations_.size() != before;
}

std::size_t AssociationRegistry::size() const noexcept { return associations_.size(); }

ServerSession::ServerSession(ServerConfig config) : config_(std::move(config)) {
    if (config_.server_nonce.empty()) config_.server_nonce = randomBytes(32);
    if (config_.server_reconnect_nonce.empty()) {
        config_.server_reconnect_nonce = randomBytes(32);
    }
    transcript_.vers_raw = intArrayRaw(config_.supported_versions);
    transcript_.cryptosuites_raw = intArrayRaw(config_.supported_suites);
    transcript_.dirs_raw = std::to_string(config_.supported_directions);
    transcript_.peer_id_raw = R"("")";
    transcript_.server_info_raw = config_.server_info_raw_json;
    transcript_.public_server_raw = config_.server_public_raw_json;
    transcript_.nonce_server_raw = json::quoteJsonString(base64UrlEncode(config_.server_nonce));
    transcript_.nai_raw = json::quoteJsonString(config_.realm);
}

ServerSession::ServerSession(ServerConfig config,
                             PersistentAssociation association)
    : ServerSession(std::move(config)) {
    persisted_ = std::move(association);
    has_persisted_ = true;
    state_.peer = persisted_.state;
    transcript_.peer_id_raw = json::quoteJsonString(persisted_.peer_id);
    transcript_.nai_raw = json::quoteJsonString(
        persisted_.nai.empty()
            ? persisted_.peer_id + "@" + persisted_.realm
            : persisted_.nai);
    transcript_.verp_raw = "1";
    transcript_.cryptosuitep_raw = std::to_string(persisted_.cryptosuite);
    transcript_.dirp_raw = "3";
    transcript_.peer_info_raw =
        persisted_.peer_info_raw_json.empty() ? "{}" : persisted_.peer_info_raw_json;
}

const ServerConfig& ServerSession::config() const noexcept { return config_; }

PeerState ServerSession::peerState() const noexcept { return state_.peer; }

const CanonicalTranscript& ServerSession::transcript() const noexcept {
    return transcript_;
}

const PersistentAssociation& ServerSession::association() const { return persisted_; }

MessageResult ServerSession::failure(ErrorCode code, const std::string& detail,
                                    const std::string& error_code) const {
    MessageResult result;
    result.status = Status::failure(code, detail);
    result.error_code = error_code;
    return result;
}

std::string ServerSession::makeServerJson(int type,
                                         const std::string& extra_json) const {
    std::string result = "{\"Type\":" + std::to_string(type);
    if (!extra_json.empty()) {
        result.push_back(',');
        result += extra_json;
    }
    result.push_back('}');
    return result;
}

MessageResult ServerSession::handleJson(const std::string& payload) {
    if (payload.size() > config_.max_json_bytes) {
        return failure(ErrorCode::LimitExceeded, "JSON payload exceeds configured limit");
    }
    Result<JsonDocument> parsed =
        JsonDocument::parse(payload, config_.max_json_depth);
    if (!parsed.ok()) {
        MessageResult result;
        result.status = parsed.status;
        return result;
    }
    const JsonValue& root = parsed.value.root();
    if (!root.isObject()) {
        return failure(ErrorCode::InvalidJson, "EAP-NOOB payload root must be a JSON object");
    }
    const JsonValue* type_value = root.find("Type");
    if (!type_value || !type_value->isInteger()) {
        return failure(ErrorCode::MissingField, "payload requires integer Type");
    }
    const int type = static_cast<int>(type_value->integer());
    if (config_.type_numbering == TypeNumbering::GatewayStage) {
        if (type < 1 || type > 7) {
            return failure(ErrorCode::InvalidType,
                           "gateway profile accepts Type=1..7");
        }
        return dispatchGateway(parsed.value);
    }
    if (type < 1 || type > 9) {
        return failure(ErrorCode::InvalidType, "RFC 9140 Type must be in 1..9");
    }
    return dispatchRfc(parsed.value);
}

Status ServerSession::submitOobJson(const std::string& payload) {
    Result<OobMessage> message = OobMessage::fromJson(payload);
    if (!message.ok()) return message.status;
    return submitOob(message.value);
}

Status ServerSession::submitOobUrl(const std::string& url_or_query) {
    Result<OobMessage> message = OobMessage::fromUrlQuery(url_or_query);
    if (!message.ok()) return message.status;
    return submitOob(message.value);
}

namespace {

MessageResult acceptedMessage(std::string response_json) {
    MessageResult result;
    result.status = Status::success();
    result.response_json = std::move(response_json);
    return result;
}

MessageResult rejectedStatus(const Status& status) {
    MessageResult result;
    result.status = status;
    return result;
}

std::string normalizedRealm(const std::string& value) {
    std::string result = value;
    std::size_t at = result.find('@');
    if (at != std::string::npos) result = result.substr(at + 1);
    return result;
}

}  // namespace

Status ServerSession::initializeServerNonces() {
    if (config_.server_nonce.empty()) config_.server_nonce = randomBytes(32);
    if (config_.server_reconnect_nonce.empty()) {
        config_.server_reconnect_nonce = randomBytes(32);
    }
    return Status::success();
}

Status ServerSession::deriveInitialKeysIfNeeded() {
    return initial_keys_ready_ ? Status::success()
                               : Status::failure(ErrorCode::KeyExchangeFailed,
                                                  "initial ECDH keys were not derived");
}

Status ServerSession::deriveReconnectKeysIfNeeded() {
    return reconnect_keys_ready_ ? Status::success()
                                 : Status::failure(ErrorCode::KeyExchangeFailed,
                                                   "reconnect ECDH keys were not derived");
}

Status ServerSession::validateCommonIdentity(const JsonDocument& document,
                                             bool allow_missing_peer_id) {
    const JsonValue& root = document.root();
    const std::string expected_realm = normalizedRealm(config_.realm);

    std::string payload_realm;
    if (const JsonValue* realm = root.find("Realm"); realm && realm->isString()) {
        payload_realm = normalizedRealm(realm->string());
    } else if (const JsonValue* nai = root.find("NAI"); nai && nai->isString()) {
        payload_realm = normalizedRealm(nai->string());
    }
    if (!payload_realm.empty() && payload_realm != expected_realm) {
        return Status::failure(ErrorCode::RealmMismatch,
                               "Realm/NAI does not match server configuration");
    }
    if (has_persisted_ && !persisted_.realm.empty() && !payload_realm.empty() &&
        payload_realm != persisted_.realm) {
        return Status::failure(ErrorCode::RealmMismatch,
                               "Realm does not match persistent association");
    }

    const JsonValue* peer_id = root.find("PeerId");
    if (!peer_id) {
        if (!allow_missing_peer_id) {
            return Status::failure(ErrorCode::MissingField, "PeerId is required");
        }
        const std::string allocated = base64UrlEncode(randomBytes(16));
        transcript_.peer_id_raw = json::quoteJsonString(allocated);
        transcript_.nai_raw =
            json::quoteJsonString(allocated + "@" + expected_realm);
        return Status::success();
    }
    if (!peer_id->isString()) {
        return Status::failure(ErrorCode::InvalidField, "PeerId must be a JSON string");
    }
    const std::string peer_id_value = peer_id->string();
    if (!validPeerId(peer_id_value)) {
        return Status::failure(ErrorCode::InvalidField, "PeerId contains invalid characters");
    }
    if (has_persisted_ && peer_id_value != persisted_.peer_id) {
        return Status::failure(ErrorCode::PeerIdMismatch,
                                "PeerId does not match persistent association");
    }
    const std::string current_peer_id = plainJsonString(transcript_.peer_id_raw);
    if (!current_peer_id.empty() && current_peer_id != peer_id_value) {
        return Status::failure(ErrorCode::PeerIdMismatch,
                               "PeerId changed within the session");
    }

    transcript_.peer_id_raw = peer_id->raw();
    if (const JsonValue* nai = root.find("NAI"); nai && nai->isString()) {
        transcript_.nai_raw = nai->raw();
    } else if (transcript_.nai_raw.empty() ||
               transcript_.nai_raw == json::quoteJsonString(config_.realm)) {
        transcript_.nai_raw =
            json::quoteJsonString(peer_id_value + "@" + expected_realm);
    }
    return Status::success();
}

Status ServerSession::applyNegotiation(const JsonDocument& document,
                                      bool reconnect, int previous_suite) {
    const JsonValue& root = document.root();
    const JsonValue* version = root.find("Verp");
    const JsonValue* suite = root.find("Cryptosuitep");
    const JsonValue* direction = root.find("Dirp");
    const JsonValue* peer_info = root.find("PeerInfo");
    if (!version || !version->isInteger()) {
        return Status::failure(ErrorCode::MissingField, "Verp is required and must be integer");
    }
    if (!suite || !suite->isInteger()) {
        return Status::failure(ErrorCode::MissingField,
                                "Cryptosuitep is required and must be integer");
    }
    if (!direction || !direction->isInteger()) {
        return Status::failure(ErrorCode::MissingField, "Dirp is required and must be integer");
    }
    if (!peer_info || !peer_info->isObject()) {
        return Status::failure(ErrorCode::MissingField, "PeerInfo is required JSON object");
    }

    const int selected_version = static_cast<int>(version->integer());
    if (std::find(config_.supported_versions.begin(), config_.supported_versions.end(),
                  selected_version) == config_.supported_versions.end()) {
        return Status::failure(ErrorCode::InvalidField,
                                "peer selected unsupported protocol version");
    }
    const int selected_suite = static_cast<int>(suite->integer());
    if (!isSupportedCryptosuite(selected_suite)) {
        return Status::failure(ErrorCode::InvalidField,
                                "peer selected unsupported cryptosuite");
    }
    const int selected_direction = static_cast<int>(direction->integer());
    if (selected_direction < 1 || selected_direction > 3 ||
        (selected_direction & config_.supported_directions) != selected_direction) {
        return Status::failure(ErrorCode::DirectionViolation,
                                "Dirp is not supported by server Dirs");
    }

    if (!reconnect) {
        transcript_.verp_raw = version->raw();
        transcript_.cryptosuitep_raw = suite->raw();
        transcript_.dirp_raw = direction->raw();
        transcript_.peer_info_raw = peer_info->raw();
        transcript_.keying_mode_raw = "0";
        state_.reconnect_suite = 0;
        return Status::success();
    }

    const int previous_rank = persisted_.suite_rank > 0
                                  ? persisted_.suite_rank
                                  : cryptosuiteRank(previous_suite);
    const int new_rank = cryptosuiteRank(selected_suite);
    if (new_rank < previous_rank || new_rank < config_.minimum_suite_rank) {
        return Status::failure(ErrorCode::SuiteDowngrade,
                                "reconnect cryptosuite is weaker than persisted suite");
    }
    state_.reconnect_suite = selected_suite;
    state_.reconnect_keying_mode = selected_suite == previous_suite ? 2 : 3;
    transcript_.verp_raw = version->raw();
    transcript_.cryptosuitep_raw = suite->raw();
    transcript_.peer_info_raw = peer_info->raw();
    transcript_.dirs_raw = "\"\"";
    transcript_.dirp_raw = "\"\"";
    transcript_.noob_raw = "\"\"";
    transcript_.keying_mode_raw = std::to_string(state_.reconnect_keying_mode);
    return Status::success();
}

Status ServerSession::applyInitialKeyShare(const JsonDocument& document,
                                           bool reconnect) {
    const JsonValue& root = document.root();
    const char* public_name = reconnect ? "PKp2" : "PKp";
    const char* nonce_name = reconnect ? "Np2" : "Np";
    const JsonValue* public_key = root.find(public_name);
    const JsonValue* peer_nonce = root.find(nonce_name);
    if (!public_key || !public_key->isObject()) {
        return Status::failure(ErrorCode::MissingField,
                                std::string(public_name) + " is required JWK object");
    }
    if (!peer_nonce || !peer_nonce->isString()) {
        return Status::failure(ErrorCode::MissingField,
                                std::string(nonce_name) + " is required base64url string");
    }
    Result<Bytes> peer_nonce_bytes = base64UrlDecode(peer_nonce->string());
    if (!peer_nonce_bytes.ok() || peer_nonce_bytes.value.size() != 32) {
        return Status::failure(ErrorCode::InvalidLength,
                                std::string(nonce_name) + " must decode to 32 bytes");
    }

    if (reconnect) {
        transcript_.public_server_raw = config_.server_reconnect_public_raw_json;
        transcript_.nonce_server_raw =
            json::quoteJsonString(base64UrlEncode(config_.server_reconnect_nonce));
    }
    transcript_.public_peer_raw = public_key->raw();
    transcript_.nonce_peer_raw = peer_nonce->raw();

    KeyExchangeRequest request;
    request.cryptosuite = reconnect
                              ? state_.reconnect_suite
                              : rawInteger(transcript_.cryptosuitep_raw,
                                           static_cast<int>(Cryptosuite::P256Sha256));
    request.keying_mode = rawInteger(transcript_.keying_mode_raw, 0);
    request.peer_id = plainJsonString(transcript_.peer_id_raw);
    request.realm = normalizedRealm(config_.realm);
    request.server_public_raw_json = transcript_.public_server_raw;
    request.peer_public_raw_json = public_key->raw();
    request.server_nonce = reconnect ? config_.server_reconnect_nonce
                                      : config_.server_nonce;
    request.peer_nonce = peer_nonce_bytes.value;
    request.reconnect = reconnect;

    if (!config_.ecdh) {
        return Status::failure(ErrorCode::CallbackError,
                                "ECDH key exchange callback is not configured");
    }
    Result<Bytes> shared = config_.ecdh(request);
    if (!shared.ok()) return shared.status;
    if (shared.value.size() < 16) {
        return Status::failure(ErrorCode::KeyExchangeFailed,
                                "ECDH callback returned too few shared-secret bytes");
    }

    Result<KeyMaterial> keys =
        deriveKeyMaterial(shared.value, transcript_, request.cryptosuite);
    if (!keys.ok()) return keys.status;
    if (reconnect) {
        reconnect_keys_ = std::move(keys.value);
        reconnect_keys_ready_ = true;
    } else {
        initial_keys_ = std::move(keys.value);
        initial_keys_ready_ = true;
    }
    return Status::success();
}

Status ServerSession::ensureOobFingerprint(const OobMessage& oob) {
    return submitOob(oob);
}

Status ServerSession::submitOob(const OobMessage& oob) {
    if (!state_.initial_exchange_seen) {
        return Status::failure(ErrorCode::UnexpectedStage,
                                "OOB message arrived before Initial Exchange key exchange");
    }
    const std::string current_peer_id = plainJsonString(transcript_.peer_id_raw);
    if (!current_peer_id.empty() && oob.peer_id != current_peer_id) {
        return Status::failure(ErrorCode::PeerIdMismatch,
                                "OOB PeerId does not match session PeerId");
    }
    const int selected_direction = rawInteger(transcript_.dirp_raw, 3);
    if ((selected_direction & oob.direction) != oob.direction ||
        (config_.supported_directions & oob.direction) != oob.direction) {
        return Status::failure(ErrorCode::DirectionViolation,
                                "OOB Dir is outside negotiated/supported directions");
    }
    Result<Bytes> noob = base64UrlDecode(oob.noob_base64url);
    Result<Bytes> hoob = base64UrlDecode(oob.hoob_base64url);
    if (!noob.ok() || noob.value.size() != 16 || !hoob.ok() || hoob.value.size() != 16) {
        return Status::failure(ErrorCode::InvalidLength,
                                "OOB Noob/Hoob must be 16-byte base64url values");
    }

    transcript_.direction_first = oob.direction;
    transcript_.noob_raw = json::quoteJsonString(oob.noob_base64url);
    const Bytes expected_hoob = computeHoob(transcript_);
    if (!constantTimeEqual(expected_hoob, hoob.value)) {
        return Status::failure(ErrorCode::OobVerificationFailed,
                                "Hoob mismatch: transcript or Dir was tampered");
    }
    expected_hoob_ = expected_hoob;
    hoob_verified_ = true;
    state_.oob_received = true;
    state_.peer = PeerState::OobReceived;
    return Status::success();
}

Result<Bytes> ServerSession::computeExpectedMacp() const {
    Result<Bytes> result;
    if (!initial_keys_ready_) {
        result.status = Status::failure(ErrorCode::KeyExchangeFailed,
                                        "initial keys are not ready");
        return result;
    }
    CanonicalTranscript mac_transcript = transcript_;
    mac_transcript.direction_first = 1;
    result.value = computeMac(initial_keys_.kmp, mac_transcript);
    result.status = Status::success();
    return result;
}

Result<Bytes> ServerSession::computeExpectedMacs() const {
    Result<Bytes> result;
    if (!initial_keys_ready_) {
        result.status = Status::failure(ErrorCode::KeyExchangeFailed,
                                        "initial keys are not ready");
        return result;
    }
    CanonicalTranscript mac_transcript = transcript_;
    mac_transcript.direction_first = 2;
    result.value = computeMac(initial_keys_.kms, mac_transcript);
    result.status = Status::success();
    return result;
}

Result<Bytes> ServerSession::computeExpectedReconnectMacp() const {
    Result<Bytes> result;
    if (!reconnect_keys_ready_) {
        result.status = Status::failure(ErrorCode::KeyExchangeFailed,
                                        "reconnect keys are not ready");
        return result;
    }
    CanonicalTranscript mac_transcript = transcript_;
    mac_transcript.direction_first = 1;
    result.value = computeMac(reconnect_keys_.kmp, mac_transcript);
    result.status = Status::success();
    return result;
}

Result<Bytes> ServerSession::computeExpectedReconnectMacs() const {
    Result<Bytes> result;
    if (!reconnect_keys_ready_) {
        result.status = Status::failure(ErrorCode::KeyExchangeFailed,
                                        "reconnect keys are not ready");
        return result;
    }
    CanonicalTranscript mac_transcript = transcript_;
    mac_transcript.direction_first = 2;
    result.value = computeMac(reconnect_keys_.kms, mac_transcript);
    result.status = Status::success();
    return result;
}

const KeyMaterial& ServerSession::completedKeys() const {
    return state_.reconnect_completed ? reconnect_keys_ : initial_keys_;
}

const PersistentAssociation& ServerSession::completedAssociation() const {
    return persisted_;
}

MessageResult ServerSession::dispatchGateway(const JsonDocument& document) {
    const int type = static_cast<int>(document.root().find("Type")->integer());
    switch (static_cast<GatewayMessageType>(type)) {
        case GatewayMessageType::InitialCommon: return handleGatewayType1(document);
        case GatewayMessageType::InitialExchange: return handleGatewayType2(document);
        case GatewayMessageType::WaitingProbe: return handleGatewayType3(document);
        case GatewayMessageType::Completion: return handleGatewayType4(document);
        case GatewayMessageType::ReconnectNegotiation: return handleGatewayType5(document);
        case GatewayMessageType::ReconnectKeyExchange: return handleGatewayType6(document);
        case GatewayMessageType::ReconnectCompletion: return handleGatewayType7(document);
    }
    return failure(ErrorCode::InvalidType, "unsupported gateway Type");
}

MessageResult ServerSession::dispatchRfc(const JsonDocument& document) {
    const int type = static_cast<int>(document.root().find("Type")->integer());
    switch (static_cast<RfcMessageType>(type)) {
        case RfcMessageType::CommonDiscovery: return handleRfcType1(document);
        case RfcMessageType::InitialNegotiation: return handleRfcType2(document);
        case RfcMessageType::InitialKeyExchange: return handleRfcType3(document);
        case RfcMessageType::Waiting: return handleRfcType4(document);
        case RfcMessageType::CompletionNoobId: return handleRfcType5(document);
        case RfcMessageType::CompletionMac: return handleRfcType6(document);
        case RfcMessageType::ReconnectNegotiation: return handleRfcType7(document);
        case RfcMessageType::ReconnectKeyExchange: return handleRfcType8(document);
        case RfcMessageType::ReconnectMac: return handleRfcType9(document);
        case RfcMessageType::Error: break;
    }
    return failure(ErrorCode::InvalidType, "unsupported RFC 9140 Type");
}

MessageResult ServerSession::handleGatewayType1(const JsonDocument& document) {
    const JsonValue& root = document.root();
    if (state_.initial_common_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=1 common discovery already completed");
    }
    const JsonValue* peer_state = root.find("PeerState");
    if (!peer_state || !peer_state->isInteger()) {
        return failure(ErrorCode::MissingField, "Type=1 requires integer PeerState");
    }
    const int state_value = static_cast<int>(peer_state->integer());
    if (state_value < 0 || state_value > 3) {
        return failure(ErrorCode::InvalidField, "PeerState must be in 0..3 in messages");
    }
    const JsonValue* realm = root.find("Realm");
    if (!realm || !realm->isString()) {
        return failure(ErrorCode::MissingField, "Type=1 requires Realm");
    }

    Status identity = validateCommonIdentity(document, true);
    if (!identity.ok()) return rejectedStatus(identity);

    state_.initial_common_seen = true;
    state_.gateway_stage = 1;
    state_.peer = PeerState::Unregistered;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"Realm\":" + json::quoteJsonString(normalizedRealm(config_.realm)) +
        ",\"PeerState\":0,\"SleepTime\":5";
    return acceptedMessage(makeServerJson(1, extra));
}

MessageResult ServerSession::handleGatewayType2(const JsonDocument& document) {
    if (!state_.initial_common_seen || state_.gateway_stage < 1) {
        return failure(ErrorCode::UnexpectedStage, "Type=2 requires completed Type=1");
    }
    if (state_.initial_exchange_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=2 initial exchange already completed");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);
    Status negotiation = applyNegotiation(document, false, 0);
    if (!negotiation.ok()) return rejectedStatus(negotiation);
    Status key_exchange = applyInitialKeyShare(document, false);
    if (!key_exchange.ok()) return rejectedStatus(key_exchange);

    state_.initial_exchange_seen = true;
    state_.gateway_stage = 2;
    state_.peer = PeerState::WaitingForOob;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"Verp\":" + transcript_.verp_raw +
        ",\"Vers\":" + transcript_.vers_raw +
        ",\"Cryptosuitep\":" + transcript_.cryptosuitep_raw +
        ",\"Cryptosuites\":" + transcript_.cryptosuites_raw +
        ",\"Dirp\":" + transcript_.dirp_raw +
        ",\"Dirs\":" + transcript_.dirs_raw +
        ",\"PeerInfo\":" + transcript_.peer_info_raw +
        ",\"ServerInfo\":" + transcript_.server_info_raw +
        ",\"PKs\":" + transcript_.public_server_raw +
        ",\"Ns\":" + transcript_.nonce_server_raw;
    return acceptedMessage(makeServerJson(2, extra));
}

MessageResult ServerSession::handleGatewayType3(const JsonDocument& document) {
    if (!state_.initial_exchange_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=3 requires completed Type=2");
    }
    if (state_.completion_seen || state_.completed) {
        return failure(ErrorCode::StateClosed, "session has already reached completion");
    }
    const JsonValue* peer_state = document.root().find("PeerState");
    if (!peer_state || !peer_state->isInteger() || peer_state->integer() != 1) {
        return failure(ErrorCode::InvalidField,
                       "Type=3 waiting probe requires PeerState=1");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);

    state_.waiting_seen = true;
    state_.gateway_stage = 3;
    state_.peer = PeerState::WaitingForOob;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"PeerState\":1,\"SleepTime\":5";
    return acceptedMessage(makeServerJson(3, extra));
}

MessageResult ServerSession::handleGatewayType4(const JsonDocument& document) {
    if (!state_.waiting_seen || !state_.oob_received) {
        return failure(ErrorCode::UnexpectedStage,
                        "Type=4 requires Type=3 waiting and verified OOB");
    }
    if (state_.completion_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=4 completion already processed");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);

    const JsonValue& root = document.root();
    const JsonValue* noob_id = root.find("NoobId");
    const JsonValue* macp = root.find("MACp");
    if (!noob_id || !noob_id->isString() || !macp || !macp->isString()) {
        return failure(ErrorCode::MissingField, "Type=4 requires NoobId and MACp");
    }
    Result<Bytes> noob_bytes = decodedBase64JsonToken(transcript_.noob_raw);
    if (!noob_bytes.ok()) {
        return failure(ErrorCode::InvalidField, "OOB Noob is missing from transcript");
    }
    const Bytes expected_noob_id = computeNoobId(noob_bytes.value);
    if (!verifyTruncatedTag(expected_noob_id, noob_id->string(), 16)) {
        return failure(ErrorCode::OobVerificationFailed, "NoobId does not match OOB Noob",
                       "2003");
    }
    Status keys = deriveInitialKeysIfNeeded();
    if (!keys.ok()) return rejectedStatus(keys);

    CanonicalTranscript macp_transcript = transcript_;
    macp_transcript.direction_first = 1;
    const Bytes expected_macp = computeMac(initial_keys_.kmp, macp_transcript);
    if (!verifyTruncatedTag(expected_macp, macp->string(), 32)) {
        return failure(ErrorCode::MacVerificationFailed,
                       "constant-time MACp verification failed");
    }
    CanonicalTranscript macs_transcript = transcript_;
    macs_transcript.direction_first = 2;
    const Bytes expected_macs = computeMac(initial_keys_.kms, macs_transcript);

    PersistentAssociation association;
    association.peer_id = plainJsonString(transcript_.peer_id_raw);
    association.realm = normalizedRealm(config_.realm);
    association.cryptosuite =
        rawInteger(transcript_.cryptosuitep_raw, static_cast<int>(Cryptosuite::P256Sha256));
    association.suite_rank = cryptosuiteRank(association.cryptosuite);
    association.kz = initial_keys_.kz;
    association.state = PeerState::Registered;
    association.peer_info_raw_json = transcript_.peer_info_raw;
    association.nai = plainJsonString(transcript_.nai_raw);
    persisted_ = std::move(association);
    has_persisted_ = true;
    state_.completion_seen = true;
    state_.completed = true;
    state_.peer = PeerState::Registered;

    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"NoobId\":" + json::quoteJsonString(base64UrlEncode(expected_noob_id)) +
        ",\"MACs\":" + json::quoteJsonString(base64UrlEncode(expected_macs)) +
        ",\"Authenticated\":true";
    MessageResult result = acceptedMessage(makeServerJson(4, extra));
    result.authenticated = true;
    result.keys = initial_keys_;
    result.association = persisted_;
    return result;
}

MessageResult ServerSession::handleGatewayType5(const JsonDocument& document) {
    if (!has_persisted_) {
        return failure(ErrorCode::UnexpectedStage,
                        "Type=5 reconnect requires a persistent association");
    }
    if (state_.reconnect_negotiation_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=5 reconnect negotiation already done");
    }
    const JsonValue* peer_state = document.root().find("PeerState");
    if (!peer_state || !peer_state->isInteger() || peer_state->integer() != 3) {
        return failure(ErrorCode::InvalidField,
                       "Type=5 reconnect requires PeerState=3 (Reconnecting)");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);
    Status negotiation =
        applyNegotiation(document, true, persisted_.cryptosuite);
    if (!negotiation.ok()) return rejectedStatus(negotiation);

    state_.reconnect_negotiation_seen = true;
    state_.gateway_stage = 5;
    state_.peer = PeerState::Reconnecting;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"KeyingMode\":" + transcript_.keying_mode_raw +
        ",\"Cryptosuitep\":" + transcript_.cryptosuitep_raw +
        ",\"PeerState\":3";
    return acceptedMessage(makeServerJson(5, extra));
}

MessageResult ServerSession::handleGatewayType6(const JsonDocument& document) {
    if (!state_.reconnect_negotiation_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=6 requires completed Type=5");
    }
    if (state_.reconnect_key_exchange_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=6 key exchange already completed");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);
    Status key_exchange = applyInitialKeyShare(document, true);
    if (!key_exchange.ok()) return rejectedStatus(key_exchange);

    state_.reconnect_key_exchange_seen = true;
    state_.gateway_stage = 6;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"KeyingMode\":" + transcript_.keying_mode_raw +
        ",\"PKs2\":" + transcript_.public_server_raw +
        ",\"Ns2\":" + transcript_.nonce_server_raw;
    return acceptedMessage(makeServerJson(6, extra));
}

MessageResult ServerSession::handleGatewayType7(const JsonDocument& document) {
    if (!state_.reconnect_key_exchange_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=7 requires completed Type=6");
    }
    if (state_.reconnect_completion_seen) {
        return failure(ErrorCode::UnexpectedStage, "Type=7 reconnect completion already done");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);

    const JsonValue* macp2 = document.root().find("MACp2");
    if (!macp2 || !macp2->isString()) {
        return failure(ErrorCode::MissingField, "Type=7 requires MACp2");
    }
    Status keys = deriveReconnectKeysIfNeeded();
    if (!keys.ok()) return rejectedStatus(keys);

    CanonicalTranscript macp_transcript = transcript_;
    macp_transcript.direction_first = 1;
    const Bytes expected_macp2 =
        computeMac(reconnect_keys_.kmp, macp_transcript);
    if (!verifyTruncatedTag(expected_macp2, macp2->string(), 32)) {
        return failure(ErrorCode::MacVerificationFailed,
                       "constant-time MACp2 verification failed");
    }
    CanonicalTranscript macs_transcript = transcript_;
    macs_transcript.direction_first = 2;
    const Bytes expected_macs2 =
        computeMac(reconnect_keys_.kms, macs_transcript);

    persisted_.cryptosuite = state_.reconnect_suite;
    persisted_.suite_rank = cryptosuiteRank(persisted_.cryptosuite);
    persisted_.kz = reconnect_keys_.kz;
    persisted_.state = PeerState::Registered;
    persisted_.peer_info_raw_json = transcript_.peer_info_raw;
    state_.reconnect_completion_seen = true;
    state_.reconnect_completed = true;
    state_.completed = true;
    state_.peer = PeerState::Registered;

    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"MACs2\":" + json::quoteJsonString(base64UrlEncode(expected_macs2)) +
        ",\"KeyingMode\":" + transcript_.keying_mode_raw +
        ",\"Authenticated\":true";
    MessageResult result = acceptedMessage(makeServerJson(7, extra));
    result.authenticated = true;
    result.keys = reconnect_keys_;
    result.association = persisted_;
    return result;
}

MessageResult ServerSession::handleRfcType1(const JsonDocument& document) {
    return handleGatewayType1(document);
}

MessageResult ServerSession::handleRfcType2(const JsonDocument& document) {
    if (!state_.initial_common_seen || state_.gateway_stage < 1) {
        return failure(ErrorCode::UnexpectedStage, "RFC Type=2 requires Type=1");
    }
    if (state_.gateway_stage >= 2) {
        return failure(ErrorCode::UnexpectedStage, "RFC Type=2 negotiation already completed");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);
    Status negotiation = applyNegotiation(document, false, 0);
    if (!negotiation.ok()) return rejectedStatus(negotiation);
    state_.gateway_stage = 2;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"Vers\":" + transcript_.vers_raw +
        ",\"Cryptosuites\":" + transcript_.cryptosuites_raw +
        ",\"Dirs\":" + transcript_.dirs_raw +
        ",\"ServerInfo\":" + transcript_.server_info_raw;
    return acceptedMessage(makeServerJson(2, extra));
}

MessageResult ServerSession::handleRfcType3(const JsonDocument& document) {
    if (state_.gateway_stage < 2) {
        return failure(ErrorCode::UnexpectedStage, "RFC Type=3 requires Type=2");
    }
    if (state_.initial_exchange_seen) {
        return failure(ErrorCode::UnexpectedStage, "RFC Type=3 key exchange already done");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);
    Status key_exchange = applyInitialKeyShare(document, false);
    if (!key_exchange.ok()) return rejectedStatus(key_exchange);
    state_.initial_exchange_seen = true;
    state_.gateway_stage = 3;
    state_.peer = PeerState::WaitingForOob;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"PKs\":" + transcript_.public_server_raw +
        ",\"Ns\":" + transcript_.nonce_server_raw;
    return acceptedMessage(makeServerJson(3, extra));
}

MessageResult ServerSession::handleRfcType4(const JsonDocument& document) {
    return handleGatewayType3(document);
}

MessageResult ServerSession::handleRfcType5(const JsonDocument& document) {
    if (!state_.oob_received || !state_.waiting_seen) {
        return failure(ErrorCode::UnexpectedStage,
                        "RFC Type=5 requires Waiting Exchange and verified OOB");
    }
    if (state_.completion_seen) {
        return failure(ErrorCode::UnexpectedStage, "RFC completion already started");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);
    const JsonValue* noob_id = document.root().find("NoobId");
    if (!noob_id || !noob_id->isString()) {
        return failure(ErrorCode::MissingField, "RFC Type=5 requires NoobId");
    }
    Result<Bytes> noob_bytes = decodedBase64JsonToken(transcript_.noob_raw);
    if (!noob_bytes.ok()) {
        return failure(ErrorCode::InvalidField, "OOB Noob is missing from transcript");
    }
    const Bytes expected_noob_id = computeNoobId(noob_bytes.value);
    if (!verifyTruncatedTag(expected_noob_id, noob_id->string(), 16)) {
        return failure(ErrorCode::OobVerificationFailed, "NoobId discovery mismatch", "2003");
    }
    state_.completion_seen = true;
    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"NoobId\":" + json::quoteJsonString(base64UrlEncode(expected_noob_id));
    return acceptedMessage(makeServerJson(5, extra));
}

MessageResult ServerSession::handleRfcType6(const JsonDocument& document) {
    if (!state_.completion_seen || !state_.oob_received) {
        return failure(ErrorCode::UnexpectedStage, "RFC Type=6 requires Type=5 completion");
    }
    Status identity = validateCommonIdentity(document, false);
    if (!identity.ok()) return rejectedStatus(identity);
    const JsonValue* macp = document.root().find("MACp");
    if (!macp || !macp->isString()) {
        return failure(ErrorCode::MissingField, "RFC Type=6 requires MACp");
    }
    Status keys = deriveInitialKeysIfNeeded();
    if (!keys.ok()) return rejectedStatus(keys);
    CanonicalTranscript macp_transcript = transcript_;
    macp_transcript.direction_first = 1;
    const Bytes expected_macp = computeMac(initial_keys_.kmp, macp_transcript);
    if (!verifyTruncatedTag(expected_macp, macp->string(), 32)) {
        return failure(ErrorCode::MacVerificationFailed,
                       "constant-time MACp verification failed");
    }
    CanonicalTranscript macs_transcript = transcript_;
    macs_transcript.direction_first = 2;
    const Bytes expected_macs = computeMac(initial_keys_.kms, macs_transcript);

    PersistentAssociation association;
    association.peer_id = plainJsonString(transcript_.peer_id_raw);
    association.realm = normalizedRealm(config_.realm);
    association.cryptosuite =
        rawInteger(transcript_.cryptosuitep_raw, static_cast<int>(Cryptosuite::P256Sha256));
    association.suite_rank = cryptosuiteRank(association.cryptosuite);
    association.kz = initial_keys_.kz;
    association.state = PeerState::Registered;
    association.peer_info_raw_json = transcript_.peer_info_raw;
    association.nai = plainJsonString(transcript_.nai_raw);
    persisted_ = std::move(association);
    has_persisted_ = true;
    state_.completed = true;
    state_.peer = PeerState::Registered;

    const std::string extra =
        "\"PeerId\":" + transcript_.peer_id_raw +
        ",\"MACs\":" + json::quoteJsonString(base64UrlEncode(expected_macs)) +
        ",\"Authenticated\":true";
    MessageResult result = acceptedMessage(makeServerJson(6, extra));
    result.authenticated = true;
    result.keys = initial_keys_;
    result.association = persisted_;
    return result;
}

MessageResult ServerSession::handleRfcType7(const JsonDocument& document) {
    return handleGatewayType5(document);
}

MessageResult ServerSession::handleRfcType8(const JsonDocument& document) {
    return handleGatewayType6(document);
}

MessageResult ServerSession::handleRfcType9(const JsonDocument& document) {
    return handleGatewayType7(document);
}

}  // namespace eap_noob

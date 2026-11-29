#include "keyring_audit.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace keyring_audit {
namespace {

using Bytes = std::vector<std::uint8_t>;

struct IndexedKey {
    const KeyObject* key;
    std::size_t index;
};

struct KeyIndex {
    std::unordered_map<std::int32_t, IndexedKey> by_serial;

    [[nodiscard]] const KeyObject* find(std::int32_t serial) const {
        const auto iterator = by_serial.find(serial);
        return iterator == by_serial.end() ? nullptr : iterator->second.key;
    }
};

bool is_keyring(const KeyObject& key) {
    return key.type == KeyType::Keyring;
}

bool is_sensitive(const KeyObject& key) {
    return key.type == KeyType::User || key.type == KeyType::Logon ||
           key.type == KeyType::Encrypted;
}

bool is_defined_type(KeyType type) {
    switch (type) {
        case KeyType::Keyring:
        case KeyType::User:
        case KeyType::Logon:
        case KeyType::Asymmetric:
        case KeyType::Encrypted:
            return true;
    }
    return false;
}

bool is_application_root(RootKind kind) {
    return kind == RootKind::Session || kind == RootKind::Process ||
           kind == RootKind::Thread || kind == RootKind::User;
}

bool is_trust_root(RootKind kind) {
    return kind == RootKind::BuiltinTrustedKeys || kind == RootKind::Platform;
}

bool is_system_trust_root(const KeyringRoot& root) {
    if (is_trust_root(root.kind)) {
        return true;
    }
    static const std::array<const char*, 6> names{{
        ".builtin_trusted_keys",
        "builtin_trusted_keys",
        ".secondary_trusted_keys",
        "secondary_trusted_keys",
        ".platform",
        "platform",
    }};
    return std::any_of(names.begin(), names.end(),
                       [&root](const char* name) { return root.name == name; });
}

bool is_defined_root_kind(RootKind kind) {
    switch (kind) {
        case RootKind::Session:
        case RootKind::Process:
        case RootKind::Thread:
        case RootKind::User:
        case RootKind::BuiltinTrustedKeys:
        case RootKind::Platform:
            return true;
    }
    return false;
}

void add_violation(AuditResult& result, ViolationCode code, std::int32_t key_serial,
                   std::int32_t root_serial, std::string path, std::string message) {
    result.violations.push_back(
        Violation{code, key_serial, root_serial, std::move(path), std::move(message)});
}

std::string serial_text(std::int32_t serial) {
    return std::to_string(serial);
}

// Returns true if target is reachable by following keyring links from start.
bool reachable_from(const KeyIndex& index, std::int32_t start, std::int32_t target,
                    bool include_start = true) {
    if (include_start && start == target) {
        return true;
    }

    const KeyObject* root = index.find(start);
    if (root == nullptr || !is_keyring(*root)) {
        return false;
    }

    std::vector<std::int32_t> pending(root->links.begin(), root->links.end());
    std::unordered_set<std::int32_t> visited;
    while (!pending.empty()) {
        const std::int32_t serial = pending.back();
        pending.pop_back();
        if (serial == target) {
            return true;
        }
        if (!visited.insert(serial).second) {
            continue;
        }
        const KeyObject* key = index.find(serial);
        if (key != nullptr && is_keyring(*key)) {
            pending.insert(pending.end(), key->links.begin(), key->links.end());
        }
    }
    return false;
}

bool is_possessor(const KeyObject& key, const Credentials& credentials,
                  const KeyIndex& index) {
    for (const std::int32_t root_serial : credentials.possessor_keyring_serials) {
        if (reachable_from(index, root_serial, key.serial)) {
            return true;
        }
    }
    return false;
}

void validate_objects(const Snapshot& snapshot, const AuditOptions& options,
                      AuditResult& result, KeyIndex& index) {
    std::unordered_set<std::int32_t> seen_serials;
    for (std::size_t position = 0; position < snapshot.keys.size(); ++position) {
        const KeyObject& key = snapshot.keys[position];
        const std::string path = "key[" + std::to_string(position) + "]";

        if (!is_defined_type(key.type)) {
            add_violation(result, ViolationCode::InvalidKeyType, key.serial, 0, path,
                          "key type is not a supported Linux key type");
        }

        if (key.serial <= 0) {
            add_violation(result, ViolationCode::InvalidKeySerial, key.serial, 0, path,
                          "key_serial_t must be a positive non-zero integer");
            continue;
        }

        if (!seen_serials.insert(key.serial).second) {
            add_violation(result, ViolationCode::DuplicateKeySerial, key.serial, 0, path,
                          "key_serial_t values must be globally unique");
            continue;
        }
        index.by_serial.emplace(key.serial, IndexedKey{&key, position});

        if (!is_keyring(key) && !key.links.empty()) {
            add_violation(result, ViolationCode::LinksOnNonKeyring, key.serial, 0, path,
                          "only keyring objects may contain child links");
        }

        if ((key.perm & key_perm::kReservedMask) != 0U) {
            add_violation(result, ViolationCode::ReservedPermissionBits, key.serial, 0,
                          path, "reserved key_perm_t bits 7:6 in every byte must be zero");
        }

        const std::uint32_t other =
            permission_segment(key.perm, PermissionClass::Other);
        if (!key.publicly_accessible) {
            const std::array<std::pair<std::uint32_t, ViolationCode>, 4> denied_other{{
                {key_perm::kRead, ViolationCode::OtherReadPermission},
                {key_perm::kWrite, ViolationCode::OtherWritePermission},
                {key_perm::kLink, ViolationCode::OtherLinkPermission},
                {key_perm::kSetattr, ViolationCode::OtherSetattrPermission},
            }};
            for (const auto& entry : denied_other) {
                if ((other & entry.first) != 0U) {
                    add_violation(result, entry.second, key.serial, 0, path,
                                  "private key grants a dangerous KEY_OTH permission");
                }
            }
        }

        if (key.type == KeyType::Logon) {
            const std::uint32_t readable = key_perm::kRead |
                                           (key_perm::kRead << key_perm::kGroupShift) |
                                           (key_perm::kRead << key_perm::kUserShift) |
                                           (key_perm::kRead << key_perm::kPossessorShift);
            if ((key.perm & readable) != 0U) {
                add_violation(result, ViolationCode::LogonReadPermission, key.serial, 0,
                              path, "logon keys are write-only and must not grant READ");
            }
        }

        if (is_sensitive(key)) {
            const std::uint32_t group =
                permission_segment(key.perm, PermissionClass::Group);
            if ((group & key_perm::kRead) != 0U) {
                add_violation(result, ViolationCode::SensitiveGroupRead, key.serial, 0,
                              path, "sensitive key must not grant READ to KEY_GRP");
            }
            if ((group & key_perm::kSetattr) != 0U) {
                add_violation(result, ViolationCode::SensitiveGroupSetattr, key.serial, 0,
                              path, "sensitive key must not grant SETATTR to KEY_GRP");
            }
        }

        if (key.high_risk_temporary && options.require_expiry_for_high_risk &&
            !key.expiry.has_value()) {
            add_violation(result, ViolationCode::MissingExpiry, key.serial, 0, path,
                          "high-risk temporary key must have an expiry timestamp");
        }
        if (key.high_risk_temporary && key.active && options.audit_time > 0 &&
            key.expiry.has_value() && *key.expiry <= options.audit_time) {
            add_violation(result, ViolationCode::ExpiredKey, key.serial, 0, path,
                          "high-risk temporary key is expired but still active");
        }
    }

    for (std::size_t position = 0; position < snapshot.keys.size(); ++position) {
        const KeyObject& key = snapshot.keys[position];
        if (key.serial <= 0 || !is_keyring(key)) {
            continue;
        }
        for (const std::int32_t target : key.links) {
            if (index.find(target) == nullptr) {
                add_violation(result, ViolationCode::MissingLinkTarget, key.serial, 0,
                              "key[" + std::to_string(position) + "].links",
                              "link target " + serial_text(target) + " does not exist");
            }
        }
    }
}

void find_cycles_and_depths(const Snapshot& snapshot, const KeyIndex& index,
                            const AuditOptions& options, AuditResult& result) {
    enum class Colour { White, Grey, Black };
    std::unordered_map<std::int32_t, Colour> colours;
    for (const KeyObject& key : snapshot.keys) {
        if (key.serial > 0 && is_keyring(key)) {
            colours.emplace(key.serial, Colour::White);
        }
    }

    std::vector<std::int32_t> stack;
    std::unordered_set<std::string> reported_cycles;
    std::unordered_set<std::int32_t> reported_depth;

    const auto visit = [&](const auto& self, const KeyObject& key,
                           std::int32_t depth) -> void {
        if (depth > options.max_keyring_depth) {
            if (reported_depth.insert(key.serial).second) {
                add_violation(result, ViolationCode::KeyringDepthExceeded, key.serial, 0,
                              "depth=" + std::to_string(depth),
                              "keyring nesting exceeds KEYRING_SEARCH_MAX_DEPTH");
            }
            return;
        }

        colours[key.serial] = Colour::Grey;
        stack.push_back(key.serial);
        for (const std::int32_t target_serial : key.links) {
            const KeyObject* target = index.find(target_serial);
            if (target == nullptr || !is_keyring(*target)) {
                continue;
            }
            const auto colour = colours.find(target_serial);
            if (colour == colours.end()) {
                continue;
            }
            if (colour->second == Colour::Grey) {
                const auto begin =
                    std::find(stack.begin(), stack.end(), target_serial);
                std::string cycle;
                for (auto iterator = begin; iterator != stack.end(); ++iterator) {
                    if (!cycle.empty()) {
                        cycle += " -> ";
                    }
                    cycle += serial_text(*iterator);
                }
                cycle += " -> " + serial_text(target_serial);
                if (reported_cycles.insert(cycle).second) {
                    add_violation(result, ViolationCode::KeyringCycle, target_serial, 0,
                                  cycle, "direct or indirect keyring cycle detected");
                }
            } else if (colour->second == Colour::White) {
                self(self, *target, depth + 1);
            }
        }
        stack.pop_back();
        colours[key.serial] = Colour::Black;
    };

    for (const KeyObject& key : snapshot.keys) {
        if (key.serial <= 0 || !is_keyring(key)) {
            continue;
        }
        const auto colour = colours.find(key.serial);
        if (colour != colours.end() && colour->second == Colour::White) {
            visit(visit, key, 1);
        }
    }
}

void collect_reachable(const KeyIndex& index, std::int32_t root_serial,
                       std::unordered_set<std::int32_t>& reachable,
                       std::unordered_set<std::int32_t>& visited_keyrings) {
    reachable.insert(root_serial);
    const KeyObject* root = index.find(root_serial);
    if (root == nullptr || !is_keyring(*root)) {
        return;
    }

    std::vector<std::int32_t> pending(root->links.begin(), root->links.end());
    while (!pending.empty()) {
        const std::int32_t serial = pending.back();
        pending.pop_back();
        reachable.insert(serial);
        if (!visited_keyrings.insert(serial).second) {
            continue;
        }
        const KeyObject* key = index.find(serial);
        if (key != nullptr && is_keyring(*key)) {
            pending.insert(pending.end(), key->links.begin(), key->links.end());
        }
    }
}

void audit_root_isolation(const Snapshot& snapshot, AuditResult& result,
                          const KeyIndex& index,
                          std::unordered_set<std::int32_t>& trust_reachable) {
    for (const KeyringRoot& root : snapshot.roots) {
        const KeyObject* root_key = index.find(root.serial);
        if (root.serial <= 0 || root_key == nullptr) {
            add_violation(result, ViolationCode::InvalidAuditRoot, root.serial, root.serial,
                          "root", "root keyring serial does not exist");
            continue;
        }
        if (!is_keyring(*root_key)) {
            add_violation(result, ViolationCode::RootNotKeyring, root.serial, root.serial,
                          "root", "audit root must reference a keyring object");
            continue;
        }
        if (!is_defined_root_kind(root.kind)) {
            add_violation(result, ViolationCode::InvalidAuditRoot, root.serial,
                          root.serial, "root", "unknown audit root kind");
            continue;
        }

        result.audited_roots.push_back(root.serial);
        std::unordered_set<std::int32_t> reachable;
        std::unordered_set<std::int32_t> visited_keyrings;
        collect_reachable(index, root.serial, reachable, visited_keyrings);

        if (is_application_root(root.kind) && !is_system_trust_root(root)) {
            for (const std::int32_t serial : reachable) {
                const KeyObject* key = index.find(serial);
                if (key == nullptr || !is_sensitive(*key)) {
                    continue;
                }
                const bool namespace_mismatch = key->user_ns_id != root.user_ns_id;
                const bool session_mismatch = key->session_id != root.session_id;
                if (namespace_mismatch || session_mismatch) {
                    add_violation(
                        result, ViolationCode::CrossNamespaceKeyLeak, key->serial,
                        root.serial,
                        "root[" + serial_text(root.serial) + "] -> key[" +
                            serial_text(key->serial) + "]",
                        "sensitive key is reachable outside its owning user_ns/session");
                }
            }
        } else if (is_system_trust_root(root)) {
            for (const std::int32_t serial : reachable) {
                const KeyObject* key = index.find(serial);
                if (key != nullptr && key->type == KeyType::Asymmetric) {
                    trust_reachable.insert(serial);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Strict DER / X.509 parser
// ---------------------------------------------------------------------------

struct Tlv {
    std::uint8_t tag{};
    std::size_t begin{};
    std::size_t length{};
};

class DerReader {
public:
    DerReader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    [[nodiscard]] const std::uint8_t* data() const { return data_; }
    [[nodiscard]] bool empty() const { return position_ == size_; }
    [[nodiscard]] std::size_t remaining() const { return size_ - position_; }
    [[nodiscard]] std::uint8_t peek_tag() const { return data_[position_]; }

    bool read(std::uint8_t expected_tag, Tlv& value, std::string& error) {
        if (!read_any(value, error)) {
            return false;
        }
        if (value.tag != expected_tag) {
            error = "unexpected DER tag";
            return false;
        }
        return true;
    }

    bool read_any(Tlv& value, std::string& error) {
        if (position_ >= size_) {
            error = "truncated DER value";
            return false;
        }
        const std::uint8_t tag = data_[position_++];
        if ((tag & 0x1fU) == 0x1fU) {
            error = "high-tag-number DER form is not supported";
            return false;
        }
        if (position_ >= size_) {
            error = "truncated DER length";
            return false;
        }

        const std::uint8_t first_length = data_[position_++];
        std::size_t length = 0;
        if (first_length < 0x80U) {
            length = static_cast<std::size_t>(first_length);
        } else {
            const std::size_t octets = static_cast<std::size_t>(first_length & 0x7fU);
            if (octets == 0U) {
                error = "indefinite-length DER encoding is forbidden";
                return false;
            }
            if (octets > sizeof(std::size_t) || remaining() < octets) {
                error = "invalid DER long-form length";
                return false;
            }
            if (data_[position_] == 0U) {
                error = "non-minimal DER length encoding";
                return false;
            }
            for (std::size_t index = 0; index < octets; ++index) {
                const std::size_t octet = static_cast<std::size_t>(data_[position_++]);
                if (length > (std::numeric_limits<std::size_t>::max() - octet) / 256U) {
                    error = "DER length overflow";
                    return false;
                }
                length = length * 256U + octet;
            }
            if (length < 128U) {
                error = "non-minimal DER long-form length";
                return false;
            }
        }

        if (length > remaining()) {
            error = "DER value exceeds enclosing object";
            return false;
        }
        value = Tlv{tag, position_, length};
        position_ += length;
        return true;
    }

    [[nodiscard]] DerReader sub(const Tlv& value) const {
        return DerReader(data_ + value.begin, value.length);
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t position_{};
};

std::string oid_from_content(const std::uint8_t* data, std::size_t size, bool& ok) {
    ok = false;
    if (size == 0U) {
        return {};
    }

    std::vector<std::uint64_t> arcs;
    std::uint64_t value = 0;
    bool continued = false;
    for (std::size_t index = 0; index < size; ++index) {
        const std::uint8_t octet = data[index];
        if (!continued && octet == 0x80U) {
            return {};
        }
        if (value > (std::numeric_limits<std::uint64_t>::max() >> 7U)) {
            return {};
        }
        value = (value << 7U) | static_cast<std::uint64_t>(octet & 0x7fU);
        continued = (octet & 0x80U) != 0U;
        if (!continued) {
            arcs.push_back(value);
            value = 0;
        }
    }
    if (continued || arcs.empty()) {
        return {};
    }

    const std::uint64_t first_component = arcs.front();
    std::uint64_t first = 0;
    std::uint64_t second = 0;
    if (first_component < 40U) {
        first = 0U;
        second = first_component;
    } else if (first_component < 80U) {
        first = 1U;
        second = first_component - 40U;
    } else {
        first = 2U;
        second = first_component - 80U;
    }

    std::string oid = std::to_string(first) + "." + std::to_string(second);
    for (std::size_t index = 1; index < arcs.size(); ++index) {
        oid += "." + std::to_string(arcs[index]);
    }
    ok = true;
    return oid;
}

bool parse_oid(DerReader& reader, std::string& oid, std::string& error) {
    Tlv value;
    if (!reader.read(0x06U, value, error)) {
        return false;
    }
    bool ok = false;
    oid = oid_from_content(reader.sub(value).data(), value.length, ok);
    if (!ok) {
        error = "invalid DER object identifier";
        return false;
    }
    return true;
}

bool parse_algorithm_identifier(DerReader& reader, std::string& oid,
                                std::string& parameters_oid, bool& has_parameters,
                                std::string& error) {
    Tlv sequence;
    if (!reader.read(0x30U, sequence, error)) {
        return false;
    }
    DerReader body = reader.sub(sequence);
    if (!parse_oid(body, oid, error)) {
        return false;
    }
    has_parameters = false;
    parameters_oid.clear();
    if (!body.empty()) {
        Tlv parameters;
        if (!body.read_any(parameters, error)) {
            return false;
        }
        has_parameters = true;
        if (parameters.tag == 0x06U) {
            bool ok = false;
            parameters_oid =
                oid_from_content(body.sub(parameters).data(), parameters.length, ok);
            if (!ok) {
                error = "invalid algorithm parameter OID";
                return false;
            }
        } else if (parameters.tag == 0x05U && parameters.length != 0U) {
            error = "invalid NULL algorithm parameters";
            return false;
        }
    }
    if (!body.empty()) {
        error = "trailing data in AlgorithmIdentifier";
        return false;
    }
    return true;
}

bool parse_positive_integer(DerReader& reader, Bytes& magnitude, std::string& error) {
    Tlv value;
    if (!reader.read(0x02U, value, error)) {
        return false;
    }
    if (value.length == 0U) {
        error = "empty DER INTEGER";
        return false;
    }
    DerReader body = reader.sub(value);
    const std::uint8_t first = body.peek_tag();
    if ((first & 0x80U) != 0U) {
        error = "negative DER INTEGER where a positive value is required";
        return false;
    }
    const std::uint8_t* data = body.data();
    std::size_t begin = 0;
    if (value.length > 1U && data[0] == 0U) {
        if ((data[1] & 0x80U) == 0U) {
            error = "non-minimal positive DER INTEGER";
            return false;
        }
        begin = 1;
    }
    magnitude.assign(data + begin, data + value.length);
    if (magnitude.empty() ||
        std::all_of(magnitude.begin(), magnitude.end(),
                    [](std::uint8_t octet) { return octet == 0U; })) {
        error = "DER INTEGER must be non-zero";
        return false;
    }
    return true;
}

bool parse_integer_small(DerReader& reader, std::int64_t& number, std::string& error) {
    Tlv value;
    if (!reader.read(0x02U, value, error)) {
        return false;
    }
    if (value.length == 0U || value.length > sizeof(std::int64_t)) {
        error = "DER INTEGER is outside the supported range";
        return false;
    }
    DerReader body = reader.sub(value);
    const std::uint8_t* data = body.data();
    if (value.length > 1U) {
        if (data[0] == 0U && (data[1] & 0x80U) == 0U) {
            error = "non-minimal DER INTEGER";
            return false;
        }
        if (data[0] == 0xffU && (data[1] & 0x80U) != 0U) {
            error = "non-minimal negative DER INTEGER";
            return false;
        }
    }
    std::uint64_t raw = 0;
    for (std::size_t index = 0; index < value.length; ++index) {
        raw = (raw << 8U) | static_cast<std::uint64_t>(data[index]);
    }
    if ((data[0] & 0x80U) != 0U && value.length < sizeof(std::uint64_t)) {
        const unsigned shift =
            static_cast<unsigned>(value.length * static_cast<std::size_t>(8U));
        raw |= std::numeric_limits<std::uint64_t>::max() << shift;
    }
    number = static_cast<std::int64_t>(raw);
    return true;
}

bool parse_boolean(DerReader& reader, bool& value, std::string& error) {
    Tlv encoded;
    if (!reader.read(0x01U, encoded, error)) {
        return false;
    }
    if (encoded.length != 1U) {
        error = "DER BOOLEAN must contain exactly one octet";
        return false;
    }
    const std::uint8_t octet = reader.sub(encoded).peek_tag();
    if (octet != 0x00U && octet != 0xffU) {
        error = "DER BOOLEAN must be 0x00 or 0xff";
        return false;
    }
    value = octet == 0xffU;
    return true;
}

bool parse_bit_string(DerReader& reader, Bytes& bits, std::uint8_t& unused_bits,
                      std::string& error) {
    Tlv value;
    if (!reader.read(0x03U, value, error)) {
        return false;
    }
    if (value.length == 0U) {
        error = "DER BIT STRING has no unused-bits octet";
        return false;
    }
    DerReader body = reader.sub(value);
    const std::uint8_t unused = body.peek_tag();
    if (unused > 7U) {
        error = "invalid DER BIT STRING unused-bits count";
        return false;
    }
    if (value.length == 1U && unused != 0U) {
        error = "empty DER BIT STRING cannot have unused bits";
        return false;
    }
    bits.assign(body.data() + 1, body.data() + value.length);
    if (unused != 0U && !bits.empty()) {
        const std::uint8_t mask =
            static_cast<std::uint8_t>((1U << static_cast<unsigned>(unused)) - 1U);
        if ((bits.back() & mask) != 0U) {
            error = "non-zero unused bits in DER BIT STRING";
            return false;
        }
    }
    unused_bits = unused;
    return true;
}

bool is_leap_year(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

int days_in_month(int year, int month) {
    static constexpr std::array<int, 12> days{
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && is_leap_year(year)) {
        return 29;
    }
    return days[static_cast<std::size_t>(month - 1)];
}

std::int64_t days_from_civil(int year, unsigned month, unsigned day) {
    int adjusted_year = year;
    if (month <= 2U) {
        --adjusted_year;
    }
    const int era = (adjusted_year >= 0 ? adjusted_year : adjusted_year - 399) / 400;
    const unsigned year_of_era =
        static_cast<unsigned>(adjusted_year - era * 400);
    const unsigned month_prime =
        static_cast<unsigned>(static_cast<int>(month) + (month > 2U ? -3 : 9));
    const unsigned day_of_year =
        (153U * month_prime + 2U) / 5U + day - 1U;
    const unsigned day_of_era =
        year_of_era * 365U + year_of_era / 4U - year_of_era / 100U + day_of_year;
    return static_cast<std::int64_t>(era) * 146097 +
           static_cast<std::int64_t>(day_of_era) - 719468;
}

bool parse_two_digits(const std::uint8_t* data, std::size_t offset, int& value) {
    if (data[offset] < static_cast<std::uint8_t>('0') ||
        data[offset] > static_cast<std::uint8_t>('9') ||
        data[offset + 1U] < static_cast<std::uint8_t>('0') ||
        data[offset + 1U] > static_cast<std::uint8_t>('9')) {
        return false;
    }
    value = static_cast<int>(data[offset] - static_cast<std::uint8_t>('0')) * 10 +
            static_cast<int>(data[offset + 1U] - static_cast<std::uint8_t>('0'));
    return true;
}

bool parse_four_digits(const std::uint8_t* data, std::size_t offset, int& value) {
    int high = 0;
    int low = 0;
    if (!parse_two_digits(data, offset, high) ||
        !parse_two_digits(data, offset + 2U, low)) {
        return false;
    }
    value = high * 100 + low;
    return true;
}

bool parse_time_value(const std::uint8_t* data, std::size_t size, std::uint8_t tag,
                      std::int64_t& epoch, std::string& error) {
    std::size_t offset = 0;
    int year = 0;
    if (tag == 0x17U) {
        if (size != 13U || data[12] != static_cast<std::uint8_t>('Z')) {
            error = "UTCTime must use YYMMDDHHMMSSZ";
            return false;
        }
        if (!parse_two_digits(data, 0, year)) {
            error = "invalid UTCTime year";
            return false;
        }
        year += year >= 50 ? 1900 : 2000;
        offset = 2;
    } else if (tag == 0x18U) {
        if (size != 15U || data[14] != static_cast<std::uint8_t>('Z')) {
            error = "GeneralizedTime must use YYYYMMDDHHMMSSZ";
            return false;
        }
        if (!parse_four_digits(data, 0, year)) {
            error = "invalid GeneralizedTime year";
            return false;
        }
        offset = 4;
    } else {
        error = "certificate validity uses a non-time DER type";
        return false;
    }

    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (!parse_two_digits(data, offset, month) ||
        !parse_two_digits(data, offset + 2U, day) ||
        !parse_two_digits(data, offset + 4U, hour) ||
        !parse_two_digits(data, offset + 6U, minute) ||
        !parse_two_digits(data, offset + 8U, second)) {
        error = "invalid digit in certificate time";
        return false;
    }
    if (month < 1 || month > 12 || day < 1 ||
        day > days_in_month(year, month) || hour > 23 || minute > 59 ||
        second > 59) {
        error = "certificate time is outside the valid calendar range";
        return false;
    }

    const std::int64_t days =
        days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    epoch = days * 86400 + static_cast<std::int64_t>(hour) * 3600 +
            static_cast<std::int64_t>(minute) * 60 + static_cast<std::int64_t>(second);
    return true;
}

bool parse_time(DerReader& reader, std::int64_t& epoch, std::string& error) {
    Tlv value;
    if (!reader.read_any(value, error)) {
        return false;
    }
    if (value.tag != 0x17U && value.tag != 0x18U) {
        error = "certificate validity entry is not UTC or GeneralizedTime";
        return false;
    }
    DerReader body = reader.sub(value);
    return parse_time_value(body.data(), value.length, value.tag, epoch, error);
}

bool is_strong_signature_oid(const std::string& oid) {
    static const std::array<const char*, 13> allowed{{
        "1.2.840.113549.1.1.10",   // RSASSA-PSS
        "1.2.840.113549.1.1.11",   // sha256WithRSAEncryption
        "1.2.840.113549.1.1.12",   // sha384WithRSAEncryption
        "1.2.840.113549.1.1.13",   // sha512WithRSAEncryption
        "1.2.840.113549.1.1.14",   // sha224WithRSAEncryption
        "1.2.840.10045.4.3.1",     // ecdsa-with-SHA224
        "1.2.840.10045.4.3.2",     // ecdsa-with-SHA256
        "1.2.840.10045.4.3.3",     // ecdsa-with-SHA384
        "1.2.840.10045.4.3.4",     // ecdsa-with-SHA512
        "1.3.101.112",             // Ed25519
        "1.3.101.113",             // Ed448
        "2.16.840.1.101.3.4.3.1",  // dsa-with-SHA224
        "2.16.840.1.101.3.4.3.2",  // dsa-with-SHA256
    }};
    return std::any_of(allowed.begin(), allowed.end(),
                       [&oid](const char* candidate) { return oid == candidate; });
}

bool modulus_bits(const Bytes& modulus, std::size_t& bits) {
    if (modulus.empty()) {
        return false;
    }
    std::uint8_t first = modulus.front();
    std::size_t leading_zero_bytes = 0;
    while (leading_zero_bytes < modulus.size() && modulus[leading_zero_bytes] == 0U) {
        ++leading_zero_bytes;
    }
    if (leading_zero_bytes == modulus.size()) {
        return false;
    }
    first = modulus[leading_zero_bytes];
    unsigned high_bits = 0;
    std::uint8_t value = first;
    while (value != 0U) {
        ++high_bits;
        value = static_cast<std::uint8_t>(value >> 1U);
    }
    bits = (modulus.size() - leading_zero_bytes - 1U) * 8U +
           static_cast<std::size_t>(high_bits);
    return true;
}

bool parse_rsa_public_key(const Bytes& key_bits, std::size_t& bits, std::string& error) {
    if (key_bits.empty()) {
        error = "empty RSA subjectPublicKey";
        return false;
    }
    DerReader outer(key_bits.data(), key_bits.size());
    Tlv sequence;
    if (!outer.read(0x30U, sequence, error) || !outer.empty()) {
        if (error.empty()) {
            error = "trailing data after RSA public key";
        }
        return false;
    }
    DerReader body = outer.sub(sequence);
    Bytes modulus;
    Bytes exponent;
    if (!parse_positive_integer(body, modulus, error) ||
        !parse_positive_integer(body, exponent, error) || !body.empty()) {
        if (error.empty()) {
            error = "trailing data in RSAPublicKey";
        }
        return false;
    }
    if (!modulus_bits(modulus, bits)) {
        error = "RSA modulus is zero";
        return false;
    }
    if (exponent.size() > sizeof(std::uint64_t)) {
        error = "RSA public exponent is too large";
        return false;
    }
    std::uint64_t public_exponent = 0;
    for (const std::uint8_t octet : exponent) {
        public_exponent = (public_exponent << 8U) | static_cast<std::uint64_t>(octet);
    }
    if (public_exponent < 3U || (public_exponent & 1U) == 0U) {
        error = "RSA public exponent must be an odd value of at least three";
        return false;
    }
    return true;
}

bool parse_ec_public_key(const std::string& curve_oid, const Bytes& key_bits,
                         bool& unsupported_curve, std::string& error) {
    unsupported_curve = false;
    std::size_t coordinate_size = 0;
    if (curve_oid == "1.2.840.10045.3.1.7") {
        coordinate_size = 32U;
    } else if (curve_oid == "1.3.132.0.34") {
        coordinate_size = 48U;
    } else {
        unsupported_curve = true;
        error = "only named ECDSA P-256 and P-384 curves are accepted";
        return false;
    }
    if (key_bits.size() != 1U + 2U * coordinate_size ||
        key_bits.front() != 0x04U) {
        error = "ECDSA key must be an uncompressed point of the named curve size";
        return false;
    }
    const bool all_zero = std::all_of(key_bits.begin() + 1, key_bits.end(),
                                      [](std::uint8_t octet) { return octet == 0U; });
    if (all_zero) {
        error = "ECDSA point cannot be the point at infinity";
        return false;
    }
    return true;
}

struct CertificateFacts {
    bool version_v3{false};
    bool serial_positive{false};
    bool weak_signature{false};
    bool signature_mismatch{false};
    bool public_key_valid{false};
    bool public_key_meets_policy{false};
    bool public_key_invalid{false};
    bool unsupported_ec_parameters{false};
    bool validity_valid{false};
    bool not_yet_valid{false};
    bool expired{false};
    bool has_basic_constraints{false};
    bool is_ca{false};
    bool has_key_usage{false};
    bool key_cert_sign{false};
    std::vector<std::pair<ViolationCode, std::string>> extension_errors;
};

bool parse_subject_public_key_info(DerReader& reader, CertificateFacts& facts,
                                   std::string& error) {
    Tlv sequence;
    if (!reader.read(0x30U, sequence, error)) {
        return false;
    }
    DerReader body = reader.sub(sequence);

    std::string algorithm_oid;
    std::string parameter_oid;
    bool has_parameters = false;
    if (!parse_algorithm_identifier(body, algorithm_oid, parameter_oid, has_parameters,
                                    error)) {
        return false;
    }
    Bytes key_bits;
    std::uint8_t unused = 0;
    if (!parse_bit_string(body, key_bits, unused, error) || !body.empty()) {
        if (error.empty()) {
            error = "trailing data in SubjectPublicKeyInfo";
        }
        return false;
    }
    if (unused != 0U) {
        error = "subjectPublicKey BIT STRING has unused bits";
        return false;
    }

    if (algorithm_oid == "1.2.840.113549.1.1.1" ||
        algorithm_oid == "1.2.840.113549.1.1.10") {
        std::size_t bits = 0;
        if (!parse_rsa_public_key(key_bits, bits, error)) {
            facts.public_key_invalid = true;
            return false;
        }
        facts.public_key_valid = true;
        facts.public_key_meets_policy = bits >= 2048U;
        return true;
    }
    if (algorithm_oid == "1.2.840.10045.2.1") {
        if (!has_parameters) {
            facts.unsupported_ec_parameters = true;
            error = "EC SubjectPublicKeyInfo is missing named-curve parameters";
            return false;
        }
        bool unsupported_curve = false;
        if (!parse_ec_public_key(parameter_oid, key_bits, unsupported_curve, error)) {
            facts.unsupported_ec_parameters = unsupported_curve;
            facts.public_key_invalid = !unsupported_curve;
            return false;
        }
        facts.public_key_valid = true;
        facts.public_key_meets_policy = true;
        return true;
    }
    facts.public_key_invalid = true;
    error = "unsupported SubjectPublicKeyInfo algorithm";
    return false;
}

bool parse_validity(DerReader& reader, std::int64_t audit_time,
                    CertificateFacts& facts, std::string& error) {
    Tlv sequence;
    if (!reader.read(0x30U, sequence, error)) {
        return false;
    }
    DerReader body = reader.sub(sequence);
    std::int64_t not_before = 0;
    std::int64_t not_after = 0;
    if (!parse_time(body, not_before, error) ||
        !parse_time(body, not_after, error) || !body.empty()) {
        if (error.empty()) {
            error = "trailing data in certificate validity";
        }
        return false;
    }
    if (not_before > not_after) {
        error = "certificate notBefore is later than notAfter";
        return false;
    }
    facts.validity_valid = true;
    facts.not_yet_valid = audit_time < not_before;
    facts.expired = audit_time > not_after;
    return true;
}

bool parse_basic_constraints(const Bytes& encoded, CertificateFacts& facts,
                             std::string& error) {
    DerReader outer(encoded.data(), encoded.size());
    Tlv sequence;
    if (!outer.read(0x30U, sequence, error) || !outer.empty()) {
        if (error.empty()) {
            error = "trailing data after BasicConstraints";
        }
        return false;
    }
    DerReader body = outer.sub(sequence);
    bool ca = false;
    if (!body.empty() && body.peek_tag() == 0x01U) {
        if (!parse_boolean(body, ca, error)) {
            return false;
        }
        if (!ca) {
            error = "DER BasicConstraints must omit the default FALSE cA value";
            return false;
        }
    }
    if (!body.empty() && body.peek_tag() == 0x02U) {
        std::int64_t path_length = 0;
        if (!parse_integer_small(body, path_length, error) || path_length < 0) {
            if (error.empty()) {
                error = "BasicConstraints pathLenConstraint must be non-negative";
            }
            return false;
        }
    }
    if (!body.empty()) {
        error = "trailing data in BasicConstraints";
        return false;
    }
    facts.has_basic_constraints = true;
    facts.is_ca = ca;
    return true;
}

bool parse_key_usage(const Bytes& encoded, CertificateFacts& facts,
                     std::string& error) {
    DerReader outer(encoded.data(), encoded.size());
    Bytes unused_bits;
    std::uint8_t unused = 0;
    if (!parse_bit_string(outer, unused_bits, unused, error) || !outer.empty()) {
        if (error.empty()) {
            error = "trailing data after KeyUsage";
        }
        return false;
    }
    (void)unused;
    if (unused_bits.empty()) {
        facts.has_key_usage = true;
        facts.key_cert_sign = false;
        return true;
    }
    facts.has_key_usage = true;
    facts.key_cert_sign = (unused_bits.front() & 0x04U) != 0U;
    return true;
}

bool parse_extensions(DerReader& reader, CertificateFacts& facts,
                      bool reject_unknown_critical, std::string& error) {
    Tlv explicit_extensions;
    if (!reader.read(0xa3U, explicit_extensions, error)) {
        return false;
    }
    DerReader explicit_body = reader.sub(explicit_extensions);
    Tlv sequence;
    if (!explicit_body.read(0x30U, sequence, error) ||
        !explicit_body.empty()) {
        if (error.empty()) {
            error = "trailing data after certificate extensions";
        }
        return false;
    }
    DerReader body = explicit_body.sub(sequence);
    std::unordered_set<std::string> seen;
    while (!body.empty()) {
        Tlv extension;
        if (!body.read(0x30U, extension, error)) {
            return false;
        }
        DerReader extension_body = body.sub(extension);
        std::string oid;
        if (!parse_oid(extension_body, oid, error)) {
            return false;
        }
        bool critical = false;
        if (!extension_body.empty() && extension_body.peek_tag() == 0x01U) {
            if (!parse_boolean(extension_body, critical, error)) {
                return false;
            }
            if (!critical) {
                error = "DER Extension must omit the default FALSE critical value";
                return false;
            }
        }
        Tlv value;
        if (!extension_body.read(0x04U, value, error) || !extension_body.empty()) {
            if (error.empty()) {
                error = "truncated or trailing data in X.509 Extension";
            }
            return false;
        }
        if (!seen.insert(oid).second) {
            facts.extension_errors.emplace_back(
                ViolationCode::DuplicateCertificateExtension,
                "duplicate certificate extension " + oid);
            continue;
        }

        Bytes content(extension_body.data() + value.begin,
                      extension_body.data() + value.begin + value.length);
        std::string extension_error;
        if (oid == "2.5.29.19") {
            if (!parse_basic_constraints(content, facts, extension_error)) {
                facts.extension_errors.emplace_back(
                    ViolationCode::InvalidCertificateExtension,
                    "invalid BasicConstraints: " + extension_error);
            }
        } else if (oid == "2.5.29.15") {
            if (!parse_key_usage(content, facts, extension_error)) {
                facts.extension_errors.emplace_back(
                    ViolationCode::InvalidCertificateExtension,
                    "invalid KeyUsage: " + extension_error);
            }
        } else if (critical && reject_unknown_critical) {
            facts.extension_errors.emplace_back(
                ViolationCode::UnknownCriticalExtension,
                "unknown critical certificate extension " + oid);
        }
    }
    return true;
}

bool parse_certificate_tbs(DerReader& reader, std::int64_t audit_time,
                           bool reject_unknown_critical, CertificateFacts& facts,
                           std::string& tbs_signature_oid, std::string& error) {
    Tlv tbs;
    if (!reader.read(0x30U, tbs, error)) {
        return false;
    }
    DerReader body = reader.sub(tbs);

    if (!body.empty() && body.peek_tag() == 0xa0U) {
        Tlv version_explicit;
        if (!body.read(0xa0U, version_explicit, error)) {
            return false;
        }
        DerReader version_body = body.sub(version_explicit);
        std::int64_t version = 0;
        if (!parse_integer_small(version_body, version, error) ||
            !version_body.empty()) {
            if (error.empty()) {
                error = "trailing data in certificate version";
            }
            return false;
        }
        facts.version_v3 = version == 2;
    }

    Bytes serial;
    if (!parse_positive_integer(body, serial, error)) {
        return false;
    }
    facts.serial_positive = true;

    std::string parameters_oid;
    bool has_parameters = false;
    if (!parse_algorithm_identifier(body, tbs_signature_oid, parameters_oid,
                                    has_parameters, error)) {
        return false;
    }
    facts.weak_signature = !is_strong_signature_oid(tbs_signature_oid);

    Tlv issuer;
    if (!body.read(0x30U, issuer, error)) {
        return false;
    }

    if (!parse_validity(body, audit_time, facts, error)) {
        return false;
    }

    Tlv subject;
    if (!body.read(0x30U, subject, error)) {
        return false;
    }

    if (!parse_subject_public_key_info(body, facts, error)) {
        return false;
    }

    if (!body.empty() && (body.peek_tag() == 0x81U || body.peek_tag() == 0x82U)) {
        Tlv unique_id;
        if (!body.read_any(unique_id, error)) {
            return false;
        }
    }
    if (!body.empty() && (body.peek_tag() == 0x81U || body.peek_tag() == 0x82U)) {
        Tlv unique_id;
        if (!body.read_any(unique_id, error)) {
            return false;
        }
    }
    if (!body.empty() && body.peek_tag() == 0xa3U) {
        if (!parse_extensions(body, facts, reject_unknown_critical, error)) {
            return false;
        }
    }
    if (!body.empty()) {
        error = "trailing data in TBSCertificate";
        return false;
    }
    return true;
}

bool parse_certificate(const std::vector<std::uint8_t>& payload,
                       std::int64_t audit_time, bool reject_unknown_critical,
                       CertificateFacts& facts, std::string& error) {
    DerReader outer(payload.data(), payload.size());
    Tlv certificate;
    if (!outer.read(0x30U, certificate, error) || !outer.empty()) {
        if (error.empty()) {
            error = "trailing garbage after top-level certificate SEQUENCE";
        }
        return false;
    }
    DerReader body = outer.sub(certificate);

    std::string tbs_signature_oid;
    if (!parse_certificate_tbs(body, audit_time, reject_unknown_critical, facts,
                               tbs_signature_oid, error)) {
        return false;
    }
    std::string outer_signature_oid;
    std::string parameters_oid;
    bool has_parameters = false;
    if (!parse_algorithm_identifier(body, outer_signature_oid, parameters_oid,
                                    has_parameters, error)) {
        return false;
    }
    facts.weak_signature =
        facts.weak_signature || !is_strong_signature_oid(outer_signature_oid);
    facts.signature_mismatch = outer_signature_oid != tbs_signature_oid;

    Bytes signature;
    std::uint8_t unused = 0;
    if (!parse_bit_string(body, signature, unused, error) || !body.empty()) {
        if (error.empty()) {
            error = "trailing data after certificate signature";
        }
        return false;
    }
    if (signature.empty() || unused != 0U) {
        error = "certificate signature BIT STRING is empty or has unused bits";
        return false;
    }
    return true;
}

void audit_one_certificate(const KeyObject& key, std::int64_t audit_time,
                           bool trust_anchor, const AuditOptions& options,
                           AuditResult& result) {
    CertificateFacts facts;
    std::string error;
    if (!parse_certificate(key.payload, audit_time,
                           options.reject_unknown_critical_extensions, facts, error)) {
        if (facts.unsupported_ec_parameters) {
            add_violation(result, ViolationCode::UnsupportedEcParameters, key.serial, 0,
                          "asymmetric.payload", error);
        } else if (facts.public_key_invalid) {
            add_violation(result, ViolationCode::InvalidSubjectPublicKey, key.serial, 0,
                          "asymmetric.payload", error);
        } else {
            add_violation(result, ViolationCode::InvalidCertificateDer, key.serial, 0,
                          "asymmetric.payload",
                          "strict X.509 DER decode failed: " + error);
        }
        return;
    }
    if (!facts.version_v3) {
        add_violation(result, ViolationCode::UnsupportedCertificateVersion, key.serial,
                      0, "asymmetric.payload", "trust certificate must be X.509 v3");
    }
    if (!facts.serial_positive) {
        add_violation(result, ViolationCode::InvalidCertificateSerial, key.serial, 0,
                      "asymmetric.payload", "certificate serialNumber must be positive");
    }
    if (facts.weak_signature) {
        add_violation(result, ViolationCode::WeakOrUnsupportedSignatureAlgorithm,
                      key.serial, 0, "asymmetric.payload",
                      "MD5/SHA-1 or an unsupported signature algorithm is forbidden");
    }
    if (facts.signature_mismatch) {
        add_violation(result, ViolationCode::SignatureAlgorithmMismatch, key.serial, 0,
                      "asymmetric.payload",
                      "TBSCertificate and outer signature algorithms differ");
    }
    if (!facts.validity_valid) {
        add_violation(result, ViolationCode::InvalidCertificateValidity, key.serial, 0,
                      "asymmetric.payload", "certificate validity is malformed");
    }
    if (facts.not_yet_valid) {
        add_violation(result, ViolationCode::CertificateNotYetValid, key.serial, 0,
                      "asymmetric.payload",
                      "certificate is not valid at the audit baseline time");
    }
    if (facts.expired) {
        add_violation(result, ViolationCode::CertificateExpired, key.serial, 0,
                      "asymmetric.payload",
                      "certificate is expired at the audit baseline time");
    }
    if (!facts.public_key_valid) {
        add_violation(result, ViolationCode::InvalidSubjectPublicKey, key.serial, 0,
                      "asymmetric.payload",
                      "SubjectPublicKeyInfo could not be decoded");
    } else if (!facts.public_key_meets_policy) {
        add_violation(result, ViolationCode::RsaKeyTooSmall, key.serial, 0,
                      "asymmetric.payload", "RSA modulus must be at least 2048 bits");
    }

    for (const auto& extension_error : facts.extension_errors) {
        add_violation(result, extension_error.first, key.serial, 0,
                      "asymmetric.payload", extension_error.second);
    }

    if (facts.key_cert_sign && !facts.is_ca) {
        add_violation(result, ViolationCode::KeyCertSignWithoutCa, key.serial, 0,
                      "asymmetric.payload",
                      "KeyUsage keyCertSign is set while BasicConstraints cA is false");
    }
    if (trust_anchor) {
        if (!facts.has_basic_constraints) {
            add_violation(result, ViolationCode::MissingBasicConstraints, key.serial, 0,
                          "asymmetric.payload",
                          "system trust anchor certificate must contain "
                          "BasicConstraints");
        }
        if (!facts.is_ca) {
            add_violation(result, ViolationCode::CertificateAuthorityRequired,
                          key.serial, 0, "asymmetric.payload",
                          "system trust anchor certificate must have cA == TRUE");
        }
        if (!facts.has_key_usage) {
            add_violation(result, ViolationCode::MissingKeyUsage, key.serial, 0,
                          "asymmetric.payload",
                          "system trust anchor certificate must contain KeyUsage");
        } else if (!facts.key_cert_sign) {
            add_violation(result, ViolationCode::KeyCertSignRequired, key.serial, 0,
                          "asymmetric.payload",
                          "system trust anchor must assert KeyUsage keyCertSign");
        }
    }
}

void audit_certificates(const Snapshot& snapshot, std::int64_t audit_time,
                        const std::unordered_set<std::int32_t>& trust_reachable,
                        const AuditOptions& options, AuditResult& result) {
    for (const KeyObject& key : snapshot.keys) {
        if (key.serial <= 0 || key.type != KeyType::Asymmetric) {
            continue;
        }
        audit_one_certificate(key, audit_time,
                              trust_reachable.count(key.serial) != 0U, options,
                              result);
    }
}

std::int64_t effective_audit_time(const AuditOptions& options) {
    if (options.audit_time != 0) {
        return options.audit_time;
    }
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

}  // namespace

std::string to_string(KeyType type) {
    switch (type) {
        case KeyType::Keyring:
            return "keyring";
        case KeyType::User:
            return "user";
        case KeyType::Logon:
            return "logon";
        case KeyType::Asymmetric:
            return "asymmetric";
        case KeyType::Encrypted:
            return "encrypted";
    }
    return "invalid";
}

std::string to_string(RootKind kind) {
    switch (kind) {
        case RootKind::Session:
            return "session";
        case RootKind::Process:
            return "process";
        case RootKind::Thread:
            return "thread";
        case RootKind::User:
            return "user";
        case RootKind::BuiltinTrustedKeys:
            return ".builtin_trusted_keys";
        case RootKind::Platform:
            return ".platform";
    }
    return "invalid";
}

std::string to_string(ViolationCode code) {
    switch (code) {
        case ViolationCode::InvalidKeySerial:
            return "invalid_key_serial";
        case ViolationCode::DuplicateKeySerial:
            return "duplicate_key_serial";
        case ViolationCode::InvalidKeyType:
            return "invalid_key_type";
        case ViolationCode::LinksOnNonKeyring:
            return "links_on_non_keyring";
        case ViolationCode::MissingLinkTarget:
            return "missing_link_target";
        case ViolationCode::KeyringCycle:
            return "keyring_cycle";
        case ViolationCode::KeyringDepthExceeded:
            return "keyring_depth_exceeded";
        case ViolationCode::CrossNamespaceKeyLeak:
            return "cross_namespace_key_leak";
        case ViolationCode::ReservedPermissionBits:
            return "reserved_permission_bits";
        case ViolationCode::OtherReadPermission:
            return "other_read_permission";
        case ViolationCode::OtherWritePermission:
            return "other_write_permission";
        case ViolationCode::OtherLinkPermission:
            return "other_link_permission";
        case ViolationCode::OtherSetattrPermission:
            return "other_setattr_permission";
        case ViolationCode::LogonReadPermission:
            return "logon_read_permission";
        case ViolationCode::SensitiveGroupRead:
            return "sensitive_group_read";
        case ViolationCode::SensitiveGroupSetattr:
            return "sensitive_group_setattr";
        case ViolationCode::MissingExpiry:
            return "missing_expiry";
        case ViolationCode::ExpiredKey:
            return "expired_key";
        case ViolationCode::InvalidAuditRoot:
            return "invalid_audit_root";
        case ViolationCode::RootNotKeyring:
            return "root_not_keyring";
        case ViolationCode::InvalidCertificateDer:
            return "invalid_certificate_der";
        case ViolationCode::UnsupportedCertificateVersion:
            return "unsupported_certificate_version";
        case ViolationCode::InvalidCertificateSerial:
            return "invalid_certificate_serial";
        case ViolationCode::WeakOrUnsupportedSignatureAlgorithm:
            return "weak_or_unsupported_signature_algorithm";
        case ViolationCode::SignatureAlgorithmMismatch:
            return "signature_algorithm_mismatch";
        case ViolationCode::InvalidCertificateValidity:
            return "invalid_certificate_validity";
        case ViolationCode::CertificateNotYetValid:
            return "certificate_not_yet_valid";
        case ViolationCode::CertificateExpired:
            return "certificate_expired";
        case ViolationCode::InvalidSubjectPublicKey:
            return "invalid_subject_public_key";
        case ViolationCode::RsaKeyTooSmall:
            return "rsa_key_too_small";
        case ViolationCode::UnsupportedEcParameters:
            return "unsupported_ec_parameters";
        case ViolationCode::MissingBasicConstraints:
            return "missing_basic_constraints";
        case ViolationCode::CertificateAuthorityRequired:
            return "certificate_authority_required";
        case ViolationCode::MissingKeyUsage:
            return "missing_key_usage";
        case ViolationCode::KeyCertSignRequired:
            return "key_cert_sign_required";
        case ViolationCode::KeyCertSignWithoutCa:
            return "key_cert_sign_without_ca";
        case ViolationCode::DuplicateCertificateExtension:
            return "duplicate_certificate_extension";
        case ViolationCode::UnknownCriticalExtension:
            return "unknown_critical_extension";
        case ViolationCode::InvalidCertificateExtension:
            return "invalid_certificate_extension";
    }
    return "unknown";
}

std::uint32_t permission_segment(std::uint32_t perm, PermissionClass permission_class) {
    std::uint32_t shift = 0;
    switch (permission_class) {
        case PermissionClass::Possessor:
            shift = key_perm::kPossessorShift;
            break;
        case PermissionClass::User:
            shift = key_perm::kUserShift;
            break;
        case PermissionClass::Group:
            shift = key_perm::kGroupShift;
            break;
        case PermissionClass::Other:
            shift = key_perm::kOtherShift;
            break;
    }
    return (perm >> shift) & key_perm::kAll;
}

std::uint32_t effective_permissions(const KeyObject& key,
                                    const Credentials& credentials,
                                    const std::vector<KeyObject>& graph) {
    KeyIndex index;
    for (std::size_t position = 0; position < graph.size(); ++position) {
        const KeyObject& candidate = graph[position];
        if (candidate.serial > 0) {
            index.by_serial.emplace(candidate.serial,
                                    IndexedKey{&candidate, position});
        }
    }

    std::uint32_t permissions =
        permission_segment(key.perm, PermissionClass::Other);
    if (key.uid == credentials.uid) {
        permissions = permission_segment(key.perm, PermissionClass::User);
    } else {
        const bool primary_group = key.gid == credentials.gid;
        const bool auxiliary_group =
            std::find(credentials.supplementary_gids.begin(),
                      credentials.supplementary_gids.end(),
                      key.gid) != credentials.supplementary_gids.end();
        if (primary_group || auxiliary_group) {
            permissions = permission_segment(key.perm, PermissionClass::Group);
        }
    }
    if (is_possessor(key, credentials, index)) {
        permissions |= permission_segment(key.perm, PermissionClass::Possessor);
    }
    return permissions;
}

bool AuditResult::has(ViolationCode code) const {
    return std::any_of(violations.begin(), violations.end(),
                       [code](const Violation& violation) {
                           return violation.code == code;
                       });
}

AuditResult audit_snapshot(const Snapshot& snapshot, const AuditOptions& options) {
    const std::int64_t audit_time = effective_audit_time(options);
    AuditOptions resolved_options = options;
    resolved_options.audit_time = audit_time;
    resolved_options.max_keyring_depth =
        std::max<std::int32_t>(1, std::min(options.max_keyring_depth,
                                          kKeyringSearchMaxDepth));

    AuditResult result;
    KeyIndex index;
    validate_objects(snapshot, resolved_options, result, index);
    find_cycles_and_depths(snapshot, index, resolved_options, result);

    std::unordered_set<std::int32_t> trust_reachable;
    audit_root_isolation(snapshot, result, index, trust_reachable);
    audit_certificates(snapshot, audit_time, trust_reachable, resolved_options, result);
    return result;
}

}  // namespace keyring_audit

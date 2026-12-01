#include "oci_vfs/oci_vfs.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <set>
#include <utility>

namespace oci_vfs {
namespace {

using Byte = std::uint8_t;

std::uint32_t rotate_right(std::uint32_t value, std::uint32_t count) {
    return (value >> count) | (value << (32U - count));
}

std::string sha256_bytes(std::string_view data) {
    static constexpr std::array<std::uint32_t, 64> k{
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };

    std::array<std::uint32_t, 8> state{
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };

    std::vector<Byte> message;
    message.reserve(data.size() + 72U);
    for (const char character : data) {
        message.push_back(static_cast<Byte>(
            static_cast<unsigned char>(character)));
    }

    const std::uint64_t bit_length =
        static_cast<std::uint64_t>(data.size()) * 8U;
    message.push_back(static_cast<Byte>(0x80U));
    while ((message.size() % 64U) != 56U) {
        message.push_back(static_cast<Byte>(0U));
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        message.push_back(static_cast<Byte>(
            (bit_length >> static_cast<unsigned>(shift)) & 0xffU));
    }

    std::array<std::uint32_t, 64> words{};
    for (std::size_t offset = 0; offset < message.size(); offset += 64U) {
        for (std::size_t index = 0; index < 16U; ++index) {
            const std::size_t base = offset + index * 4U;
            words[index] =
                (static_cast<std::uint32_t>(message[base]) << 24U) |
                (static_cast<std::uint32_t>(message[base + 1U]) << 16U) |
                (static_cast<std::uint32_t>(message[base + 2U]) << 8U) |
                static_cast<std::uint32_t>(message[base + 3U]);
        }
        for (std::size_t index = 16U; index < 64U; ++index) {
            const std::uint32_t s0 =
                rotate_right(words[index - 15U], 7U) ^
                rotate_right(words[index - 15U], 18U) ^
                (words[index - 15U] >> 3U);
            const std::uint32_t s1 =
                rotate_right(words[index - 2U], 17U) ^
                rotate_right(words[index - 2U], 19U) ^
                (words[index - 2U] >> 10U);
            words[index] = words[index - 16U] + s0 + words[index - 7U] + s1;
        }

        std::uint32_t a = state[0];
        std::uint32_t b = state[1];
        std::uint32_t c = state[2];
        std::uint32_t d = state[3];
        std::uint32_t e = state[4];
        std::uint32_t f = state[5];
        std::uint32_t g = state[6];
        std::uint32_t h = state[7];

        for (std::size_t index = 0; index < 64U; ++index) {
            const std::uint32_t s1 =
                rotate_right(e, 6U) ^ rotate_right(e, 11U) ^
                rotate_right(e, 25U);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + s1 + choose + k[index] + words[index];
            const std::uint32_t s0 =
                rotate_right(a, 2U) ^ rotate_right(a, 13U) ^
                rotate_right(a, 22U);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(64U);
    for (const std::uint32_t word : state) {
        for (int shift = 28; shift >= 0; shift -= 4) {
            result.push_back(kHex[(word >> static_cast<unsigned>(shift)) &
                                  0x0fU]);
        }
    }
    return result;
}

std::string join_components(const std::vector<std::string>& components) {
    std::string result;
    for (const std::string& component : components) {
        if (!result.empty()) {
            result.push_back('/');
        }
        result += component;
    }
    return result;
}

std::vector<std::string> split_raw(std::string_view path) {
    if (path.find('\0') != std::string_view::npos) {
        throw PathError("path contains a NUL byte");
    }
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end =
            slash == std::string_view::npos ? path.size() : slash;
        if (end > start) {
            result.emplace_back(path.substr(start, end - start));
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1U;
    }
    return result;
}

std::vector<std::string> normalize_entry_components(std::string_view path) {
    if (path.empty()) {
        throw PathError("entry path must not be empty");
    }
    if (path.front() == '/') {
        throw PathError("entry path must be root-relative");
    }
    if (path.find('\0') != std::string_view::npos) {
        throw PathError("entry path contains a NUL byte");
    }
    std::vector<std::string> result;
    for (const std::string& component : split_raw(path)) {
        if (component == ".") {
            continue;
        }
        if (component == "..") {
            throw PathError("entry path must not contain '..'");
        }
        result.push_back(component);
    }
    if (result.empty()) {
        throw PathError("entry path resolves to the virtual root");
    }
    return result;
}

std::string normalize_entry_path(std::string_view path) {
    return join_components(normalize_entry_components(path));
}

bool is_dot_root_path(std::string_view path) {
    if (path.empty() || path.front() == '/') {
        return false;
    }
    const std::vector<std::string> components = split_raw(path);
    return !components.empty() &&
           std::all_of(components.begin(), components.end(),
                       [](const std::string& component) {
                           return component == ".";
                       });
}

std::vector<std::string> normalize_query_components(std::string_view path) {
    return split_raw(path);
}

std::vector<std::string> split_canonical(std::string_view path) {
    return split_raw(path);
}

bool strict_descendant(std::string_view path, std::string_view directory) {
    if (directory.empty()) {
        return !path.empty();
    }
    return path.size() > directory.size() &&
           path.compare(0U, directory.size(), directory) == 0 &&
           path[directory.size()] == '/';
}

bool same_or_descendant(std::string_view path, std::string_view directory) {
    return path == directory || strict_descendant(path, directory);
}

std::string child_path(std::string_view directory, std::string_view child) {
    if (directory.empty()) {
        return std::string(child);
    }
    std::string result(directory);
    result.push_back('/');
    result += child;
    return result;
}

std::vector<std::string> direct_children(
    const std::map<std::string, Node>& nodes, std::string_view directory) {
    std::vector<std::string> result;
    for (const auto& item : nodes) {
        if (item.first == directory) {
            continue;
        }
        if (directory.empty()) {
            if (item.first.find('/') == std::string::npos) {
                result.push_back(item.first);
            }
        } else if (strict_descendant(item.first, directory)) {
            const std::string_view tail(item.first.data() + directory.size() + 1U,
                                        item.first.size() - directory.size() - 1U);
            if (tail.find('/') == std::string_view::npos) {
                result.push_back(item.first);
            }
        }
    }
    return result;
}

bool metadata_equal(const Node& left, const Node& right) {
    return left.type == right.type && left.permissions == right.permissions &&
           left.uid == right.uid && left.gid == right.gid &&
           left.content_hash == right.content_hash &&
           left.symlink_target == right.symlink_target &&
           left.device_major == right.device_major &&
           left.device_minor == right.device_minor;
}

Node node_from_entry(const Entry& entry) {
    if (entry.permissions > 07777U) {
        throw InvalidEntryError("permission bits must fit in 07777");
    }
    if (entry.type == EntryType::Hardlink) {
        throw InvalidEntryError("hardlink entries must be resolved by apply");
    }
    if (entry.type == EntryType::Symlink && entry.link_target.empty()) {
        throw InvalidEntryError("symlink target must not be empty");
    }
    if (entry.type == EntryType::Symlink &&
        entry.link_target.find('\0') != std::string::npos) {
        throw InvalidEntryError("symlink target must not contain NUL");
    }
    Node node;
    node.type = entry.type;
    node.permissions = entry.permissions;
    node.uid = entry.uid;
    node.gid = entry.gid;
    node.content = entry.type == EntryType::Regular ? entry.content : "";
    node.content_hash = sha256_bytes(node.content);
    node.symlink_target =
        entry.type == EntryType::Symlink ? entry.link_target : "";
    node.device_major =
        (entry.type == EntryType::CharacterDevice ||
         entry.type == EntryType::BlockDevice)
            ? entry.device_major
            : 0U;
    node.device_minor =
        (entry.type == EntryType::CharacterDevice ||
         entry.type == EntryType::BlockDevice)
            ? entry.device_minor
            : 0U;
    return node;
}

void append_length_prefixed(std::string& output, std::string_view value) {
    output += std::to_string(value.size());
    output.push_back(':');
    output.append(value.data(), value.size());
    output.push_back('\n');
}

std::string canonical_entry_record(const Entry& entry) {
    std::string record;
    append_length_prefixed(record, normalize_entry_path(entry.path));
    record += std::to_string(static_cast<unsigned>(entry.type));
    record.push_back('\n');
    record += std::to_string(entry.permissions);
    record.push_back(':');
    record += std::to_string(entry.uid);
    record.push_back(':');
    record += std::to_string(entry.gid);
    record.push_back('\n');
    append_length_prefixed(
        record,
        sha256_bytes(entry.type == EntryType::Regular ? entry.content
                                                       : std::string_view{}));
    append_length_prefixed(record, entry.link_target);
    record += std::to_string(entry.device_major);
    record.push_back(':');
    record += std::to_string(entry.device_minor);
    record.push_back('\n');
    return record;
}

struct DiffState {
    std::set<std::string> whiteouts;
    std::set<std::string> opaque_dirs;
    std::set<std::string> removed;
    std::set<std::string> forced;
};

void remove_whiteouts_under(DiffState& state, std::string_view directory) {
    for (auto iterator = state.whiteouts.begin();
         iterator != state.whiteouts.end();) {
        if (strict_descendant(*iterator, directory)) {
            iterator = state.whiteouts.erase(iterator);
        } else {
            ++iterator;
        }
    }
}

bool has_opaque_ancestor(const DiffState& state, std::string_view directory) {
    for (const std::string& candidate : state.opaque_dirs) {
        if (strict_descendant(directory, candidate)) {
            return true;
        }
    }
    return false;
}

std::uint32_t path_depth(std::string_view path) {
    std::uint32_t depth = 1U;
    for (const char character : path) {
        if (character == '/') {
            ++depth;
        }
    }
    return depth;
}

}  // namespace

const char* to_string(EntryType type) {
    switch (type) {
        case EntryType::Regular:
            return "regular";
        case EntryType::Directory:
            return "directory";
        case EntryType::Symlink:
            return "symlink";
        case EntryType::Hardlink:
            return "hardlink";
        case EntryType::CharacterDevice:
            return "character-device";
        case EntryType::BlockDevice:
            return "block-device";
        case EntryType::Fifo:
            return "fifo";
    }
    return "unknown";
}

std::string sha256_hex(std::string_view data) {
    return sha256_bytes(data);
}

std::string dirname(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return "";
    }
    return std::string(path.substr(0U, slash));
}

std::string basename(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    if (slash == std::string_view::npos) {
        return std::string(path);
    }
    return std::string(path.substr(slash + 1U));
}

void Layer::add(Entry entry) {
    entries.push_back(std::move(entry));
}

void Layer::add_file(std::string path, std::string content,
                     std::uint32_t permissions, std::uint32_t uid,
                     std::uint32_t gid) {
    Entry entry;
    entry.path = std::move(path);
    entry.type = EntryType::Regular;
    entry.permissions = permissions;
    entry.uid = uid;
    entry.gid = gid;
    entry.content = std::move(content);
    entries.push_back(std::move(entry));
}

void Layer::add_directory(std::string path, std::uint32_t permissions,
                          std::uint32_t uid, std::uint32_t gid) {
    Entry entry;
    entry.path = std::move(path);
    entry.type = EntryType::Directory;
    entry.permissions = permissions;
    entry.uid = uid;
    entry.gid = gid;
    entries.push_back(std::move(entry));
}

void Layer::add_symlink(std::string path, std::string target,
                        std::uint32_t uid, std::uint32_t gid) {
    Entry entry;
    entry.path = std::move(path);
    entry.type = EntryType::Symlink;
    entry.permissions = 0777U;
    entry.uid = uid;
    entry.gid = gid;
    entry.link_target = std::move(target);
    entries.push_back(std::move(entry));
}

void Layer::add_hardlink(std::string path, std::string target,
                         std::uint32_t uid, std::uint32_t gid) {
    Entry entry;
    entry.path = std::move(path);
    entry.type = EntryType::Hardlink;
    entry.uid = uid;
    entry.gid = gid;
    entry.link_target = std::move(target);
    entries.push_back(std::move(entry));
}

void Layer::add_character_device(std::string path, std::uint32_t major,
                                 std::uint32_t minor,
                                 std::uint32_t permissions,
                                 std::uint32_t uid, std::uint32_t gid) {
    Entry entry;
    entry.path = std::move(path);
    entry.type = EntryType::CharacterDevice;
    entry.permissions = permissions;
    entry.uid = uid;
    entry.gid = gid;
    entry.device_major = major;
    entry.device_minor = minor;
    entries.push_back(std::move(entry));
}

void Layer::add_block_device(std::string path, std::uint32_t major,
                             std::uint32_t minor,
                             std::uint32_t permissions,
                             std::uint32_t uid, std::uint32_t gid) {
    Entry entry;
    entry.path = std::move(path);
    entry.type = EntryType::BlockDevice;
    entry.permissions = permissions;
    entry.uid = uid;
    entry.gid = gid;
    entry.device_major = major;
    entry.device_minor = minor;
    entries.push_back(std::move(entry));
}

void Layer::add_fifo(std::string path, std::uint32_t permissions,
                     std::uint32_t uid, std::uint32_t gid) {
    Entry entry;
    entry.path = std::move(path);
    entry.type = EntryType::Fifo;
    entry.permissions = permissions;
    entry.uid = uid;
    entry.gid = gid;
    entries.push_back(std::move(entry));
}

void Layer::add_whiteout(std::string_view path) {
    const std::string normalized = normalize_entry_path(path);
    const std::string parent = dirname(normalized);
    const std::string name = basename(normalized);
    Entry entry;
    entry.path = child_path(parent, ".wh." + name);
    entry.type = EntryType::Regular;
    entry.permissions = 0U;
    entries.push_back(std::move(entry));
}

void Layer::add_opaque(std::string_view directory) {
    std::string normalized;
    if (!directory.empty() && directory != ".") {
        normalized = normalize_entry_path(directory);
    }
    Entry entry;
    entry.path = child_path(normalized, ".wh..wh..opq");
    entry.type = EntryType::Regular;
    entry.permissions = 0U;
    entries.push_back(std::move(entry));
}

std::string Layer::digest() const {
    std::vector<std::string> records;
    records.reserve(entries.size());
    for (const Entry& entry : entries) {
        if (entry.type == EntryType::Directory &&
            is_dot_root_path(entry.path)) {
            continue;
        }
        records.push_back(canonical_entry_record(entry));
    }
    std::sort(records.begin(), records.end());

    std::string canonical("oci-vfs-layer-v1\n");
    canonical += std::to_string(records.size());
    canonical.push_back('\n');
    for (const std::string& record : records) {
        append_length_prefixed(canonical, record);
    }
    return "sha256:" + sha256_bytes(canonical);
}

Vfs Vfs::from_layers(const std::vector<Layer>& layers) {
    Vfs result;
    for (const Layer& layer : layers) {
        result.apply(layer);
    }
    return result;
}

Vfs Vfs::from_layer(const Layer& layer) {
    Vfs result;
    result.apply(layer);
    return result;
}

void Vfs::apply(const Layer& layer) {
    Vfs next = *this;
    next.apply_impl(layer);
    *this = std::move(next);
}

void Vfs::add(const Entry& entry) {
    Layer layer;
    layer.add(entry);
    apply(layer);
}

const Node* Vfs::find(std::string_view path) const {
    if (path.empty() || path == "/") {
        return nullptr;
    }
    std::string normalized;
    try {
        normalized = normalize_entry_path(path);
    } catch (const PathError&) {
        return nullptr;
    }
    const auto iterator = nodes_.find(normalized);
    return iterator == nodes_.end() ? nullptr : &iterator->second;
}

const Node& Vfs::at(std::string_view path) const {
    const Node* node = find(path);
    if (node == nullptr) {
        throw NotFoundError("path not found: " + std::string(path));
    }
    return *node;
}

bool Vfs::exists(std::string_view path) const {
    return find(path) != nullptr;
}

std::vector<std::pair<std::string, Node>> Vfs::entries() const {
    return std::vector<std::pair<std::string, Node>>(nodes_.begin(),
                                                     nodes_.end());
}

std::size_t Vfs::size() const noexcept {
    return nodes_.size();
}

bool Vfs::empty() const noexcept {
    return nodes_.empty();
}

void Vfs::clear() {
    nodes_.clear();
    next_inode_ = 1U;
}

std::string Vfs::resolve_components(std::vector<std::string> components,
                                    bool follow_final,
                                    unsigned symlink_depth) const {
    if (symlink_depth > 64U) {
        throw PathError("too many symlink levels");
    }

    std::vector<std::string> resolved;
    for (std::size_t index = 0; index < components.size(); ++index) {
        const bool final = index + 1U == components.size();
        if (components[index] == ".") {
            continue;
        }
        if (components[index] == "..") {
            if (resolved.empty()) {
                throw PathEscapeError("path escapes the virtual root");
            }
            resolved.pop_back();
            continue;
        }
        const std::string current =
            child_path(join_components(resolved), components[index]);
        const auto iterator = nodes_.find(current);
        if (iterator == nodes_.end()) {
            throw NotFoundError("path not found: " + current);
        }
        if (iterator->second.type == EntryType::Symlink &&
            (!final || follow_final)) {
            const std::string& target = iterator->second.symlink_target;
            if (target.empty()) {
                throw PathError("empty symlink target at " + current);
            }
            std::vector<std::string> next =
                target.front() == '/' ? std::vector<std::string>{}
                                      : resolved;
            const std::vector<std::string> target_components =
                split_raw(target);
            next.insert(next.end(), target_components.begin(),
                        target_components.end());
            next.insert(next.end(), components.begin() +
                                        static_cast<std::ptrdiff_t>(index + 1U),
                        components.end());
            return resolve_components(std::move(next), follow_final,
                                      symlink_depth + 1U);
        }
        if (!final && iterator->second.type != EntryType::Directory) {
            throw PathError("non-directory used as a path component: " +
                            current);
        }
        resolved.push_back(components[index]);
    }
    return join_components(resolved);
}

std::string Vfs::resolve(std::string_view path, bool follow_final) const {
    return resolve_components(normalize_query_components(path), follow_final,
                              0U);
}

std::string Vfs::locate(std::string_view path, bool follow_final) const {
    return resolve_components(normalize_query_components(path), follow_final,
                              0U);
}

std::string Vfs::prepare_parent(std::string_view path, bool create_missing) {
    std::vector<std::string> components = normalize_entry_components(path);
    if (components.size() == 1U) {
        return components.front();
    }

    std::vector<std::string> resolved;
    std::size_t index = 0U;
    unsigned restarts = 0U;
    while (index + 1U < components.size()) {
        const std::string current =
            child_path(join_components(resolved), components[index]);
        const auto iterator = nodes_.find(current);
        if (iterator == nodes_.end()) {
            if (!create_missing) {
                throw NotFoundError("parent path not found: " + current);
            }
            Node directory;
            directory.type = EntryType::Directory;
            directory.permissions = 0755U;
            directory.content_hash = sha256_bytes("");
            directory.inode = next_inode_++;
            nodes_.emplace(current, std::move(directory));
            resolved.push_back(components[index]);
            ++index;
            continue;
        }
        if (iterator->second.type == EntryType::Directory) {
            resolved.push_back(components[index]);
            ++index;
            continue;
        }
        if (iterator->second.type == EntryType::Symlink) {
            const std::string target = resolve(current, true);
            const auto target_node = nodes_.find(target);
            if (target_node == nodes_.end() ||
                target_node->second.type != EntryType::Directory) {
                throw PathError("symlink parent does not resolve to a "
                                "directory: " +
                                current);
            }
            std::vector<std::string> next = split_canonical(target);
            next.insert(
                next.end(),
                components.begin() +
                    static_cast<std::ptrdiff_t>(index + 1U),
                components.end());
            components = std::move(next);
            resolved.clear();
            index = 0U;
            ++restarts;
            if (restarts > 64U) {
                throw PathError("too many symlink levels in parent path");
            }
            continue;
        }
        if (!create_missing) {
            throw PathError("non-directory used as a path component: " +
                            current);
        }
        erase_subtree(current);
        Node directory;
        directory.type = EntryType::Directory;
        directory.permissions = 0755U;
        directory.content_hash = sha256_bytes("");
        directory.inode = next_inode_++;
        nodes_.emplace(current, std::move(directory));
        resolved.push_back(components[index]);
        ++index;
    }

    return child_path(join_components(resolved), components.back());
}

void Vfs::erase_subtree(const std::string& path) {
    if (path.empty()) {
        nodes_.clear();
        return;
    }
    const auto exact = nodes_.find(path);
    if (exact != nodes_.end()) {
        nodes_.erase(exact);
    }
    const std::string prefix = path + "/";
    auto iterator = nodes_.lower_bound(prefix);
    while (iterator != nodes_.end() &&
           iterator->first.compare(0U, prefix.size(), prefix) == 0) {
        iterator = nodes_.erase(iterator);
    }
}

void Vfs::insert_node(const Entry& entry, const std::string& path,
                      std::uint64_t inode) {
    Node node = node_from_entry(entry);
    node.inode = inode;

    const auto existing = nodes_.find(path);
    if (existing != nodes_.end()) {
        if (existing->second.type == EntryType::Directory &&
            node.type == EntryType::Directory) {
            node.inode = existing->second.inode;
            existing->second = std::move(node);
            return;
        }
        erase_subtree(path);
    }
    nodes_.emplace(path, std::move(node));
}

void Vfs::ensure_directory(const std::string& path) {
    if (path.empty()) {
        return;
    }
    const std::string canonical = prepare_parent(path, true);
    const auto iterator = nodes_.find(canonical);
    if (iterator != nodes_.end()) {
        if (iterator->second.type == EntryType::Directory) {
            return;
        }
        erase_subtree(canonical);
    }
    Node directory;
    directory.type = EntryType::Directory;
    directory.permissions = 0755U;
    directory.content_hash = sha256_bytes("");
    directory.inode = next_inode_++;
    nodes_.emplace(canonical, std::move(directory));
}

void Vfs::make_opaque(const std::string& directory) {
    if (directory.empty() || directory == ".") {
        nodes_.clear();
        return;
    }

    std::string canonical;
    try {
        canonical = locate(directory, true);
    } catch (const NotFoundError&) {
        ensure_directory(directory);
        canonical = locate(directory, true);
    }
    const auto iterator = nodes_.find(canonical);
    if (iterator != nodes_.end() &&
        iterator->second.type != EntryType::Directory) {
        erase_subtree(canonical);
        Node replacement;
        replacement.type = EntryType::Directory;
        replacement.permissions = 0755U;
        replacement.content_hash = sha256_bytes("");
        replacement.inode = next_inode_++;
        nodes_.emplace(canonical, std::move(replacement));
    } else if (iterator == nodes_.end()) {
        ensure_directory(canonical);
    }

    const std::string prefix = canonical + "/";
    auto child = nodes_.lower_bound(prefix);
    while (child != nodes_.end() &&
           child->first.compare(0U, prefix.size(), prefix) == 0) {
        child = nodes_.erase(child);
    }
}

void Vfs::apply_impl(const Layer& layer) {
    std::vector<Entry> ordinary;
    ordinary.reserve(layer.entries.size());

    for (const Entry& entry : layer.entries) {
        if (is_dot_root_path(entry.path)) {
            if (entry.type == EntryType::Directory) {
                continue;
            }
            throw InvalidEntryError(
                "the virtual root entry must be a directory");
        }
        const std::string path = normalize_entry_path(entry.path);
        const std::string name = basename(path);
        if (entry.type == EntryType::Hardlink) {
            ordinary.push_back(entry);
            continue;
        }
        if (name == ".wh..wh..opq") {
            make_opaque(dirname(path));
            continue;
        }
        if (name.size() > 4U && name.compare(0U, 4U, ".wh.") == 0) {
            const std::string parent = dirname(path);
            const std::string target =
                child_path(parent, name.substr(4U));
            if (parent.empty()) {
                erase_subtree(target);
            } else {
                try {
                    const std::string canonical =
                        prepare_parent(target, false);
                    erase_subtree(canonical);
                } catch (const NotFoundError&) {
                    // A whiteout for an already-absent parent is a no-op.
                }
            }
            continue;
        }
        ordinary.push_back(entry);
    }

    std::vector<Entry> pending_hardlinks;
    auto apply_one = [&](const Entry& entry) -> bool {
        if (entry.type == EntryType::Hardlink) {
            const std::string source = locate(entry.link_target, false);
            const auto source_node = nodes_.find(source);
            if (source_node == nodes_.end()) {
                return false;
            }
            if (source_node->second.type == EntryType::Directory) {
                throw InvalidEntryError(
                    "hardlink target is a directory: " + source);
            }
            const std::string destination = prepare_parent(entry.path, true);
            Entry source_entry;
            source_entry.path = destination;
            source_entry.type = source_node->second.type;
            source_entry.permissions = source_node->second.permissions;
            source_entry.uid = source_node->second.uid;
            source_entry.gid = source_node->second.gid;
            source_entry.content = source_node->second.content;
            source_entry.link_target = source_node->second.symlink_target;
            source_entry.device_major = source_node->second.device_major;
            source_entry.device_minor = source_node->second.device_minor;
            insert_node(source_entry, destination, source_node->second.inode);
            return true;
        }

        const std::string destination = prepare_parent(entry.path, true);
        insert_node(entry, destination, next_inode_++);
        return true;
    };

    for (const Entry& entry : ordinary) {
        if (!apply_one(entry)) {
            pending_hardlinks.push_back(entry);
        }
    }

    for (std::size_t pass = 0U; pass < 8U && !pending_hardlinks.empty();
         ++pass) {
        std::vector<Entry> still_pending;
        for (const Entry& entry : pending_hardlinks) {
            if (!apply_one(entry)) {
                still_pending.push_back(entry);
            }
        }
        if (still_pending.size() == pending_hardlinks.size()) {
            break;
        }
        pending_hardlinks = std::move(still_pending);
    }
    if (!pending_hardlinks.empty()) {
        throw NotFoundError("hardlink target not found: " +
                            pending_hardlinks.front().link_target);
    }
}

std::string Vfs::digest() const {
    std::map<std::uint64_t, std::vector<std::string>> groups;
    for (const auto& item : nodes_) {
        groups[item.second.inode].push_back(item.first);
    }
    for (auto& item : groups) {
        std::sort(item.second.begin(), item.second.end());
    }

    std::string canonical("oci-vfs-tree-v1\n");
    canonical += std::to_string(nodes_.size());
    canonical.push_back('\n');
    for (const auto& item : nodes_) {
        const Node& node = item.second;
        append_length_prefixed(canonical, item.first);
        canonical += std::to_string(static_cast<unsigned>(node.type));
        canonical.push_back('\n');
        canonical += std::to_string(node.permissions);
        canonical.push_back(':');
        canonical += std::to_string(node.uid);
        canonical.push_back(':');
        canonical += std::to_string(node.gid);
        canonical.push_back('\n');
        append_length_prefixed(canonical, node.content_hash);
        append_length_prefixed(canonical, node.symlink_target);
        canonical += std::to_string(node.device_major);
        canonical.push_back(':');
        canonical += std::to_string(node.device_minor);
        canonical.push_back('\n');
        const auto group = groups.find(node.inode);
        if (group == groups.end() || group->second.size() <= 1U) {
            canonical += "0\n";
        } else {
            canonical += "1\n";
            canonical += std::to_string(group->second.size());
            canonical.push_back('\n');
            for (const std::string& path : group->second) {
                append_length_prefixed(canonical, path);
            }
        }
    }
    return "sha256:" + sha256_bytes(canonical);
}

std::string Vfs::first_difference(const Vfs& other) const {
    auto left = nodes_.begin();
    auto right = other.nodes_.begin();
    while (left != nodes_.end() && right != other.nodes_.end()) {
        if (left->first != right->first) {
            return "path set differs at '" + left->first + "' and '" +
                   right->first + "'";
        }
        if (!metadata_equal(left->second, right->second)) {
            return "metadata differs at '" + left->first + "'";
        }
        ++left;
        ++right;
    }
    if (left != nodes_.end()) {
        return "extra path in left tree: '" + left->first + "'";
    }
    if (right != other.nodes_.end()) {
        return "extra path in right tree: '" + right->first + "'";
    }

    std::map<std::uint64_t, std::vector<std::string>> left_groups;
    std::map<std::uint64_t, std::vector<std::string>> right_groups;
    for (const auto& item : nodes_) {
        left_groups[item.second.inode].push_back(item.first);
    }
    for (const auto& item : other.nodes_) {
        right_groups[item.second.inode].push_back(item.first);
    }
    for (auto& item : left_groups) {
        std::sort(item.second.begin(), item.second.end());
    }
    for (auto& item : right_groups) {
        std::sort(item.second.begin(), item.second.end());
    }
    for (const auto& item : nodes_) {
        const std::vector<std::string>& left_group =
            left_groups.at(item.second.inode);
        const std::vector<std::string>& right_group =
            right_groups.at(other.nodes_.at(item.first).inode);
        if (left_group != right_group) {
            return "hardlink group differs at '" + item.first + "'";
        }
    }
    return "";
}

bool Vfs::equivalent(const Vfs& other) const {
    return first_difference(other).empty();
}

Layer diff(const Vfs& base, const Vfs& target) {
    if (base.equivalent(target)) {
        return Layer{};
    }

    const auto& source = base.nodes_;
    const auto& destination = target.nodes_;
    DiffState state;

    // A whiteout removes the lowest missing path. If an ancestor exists in the
    // target as a non-directory, its replacement entry implicitly clears the
    // whole source subtree and no explicit whiteout is needed.
    for (const auto& item : source) {
        if (destination.find(item.first) != destination.end()) {
            continue;
        }
        std::vector<std::string> prefix;
        const std::vector<std::string> components =
            split_canonical(item.first);
        bool implicit_replacement = false;
        std::string removal;
        for (const std::string& component : components) {
            prefix.push_back(component);
            const std::string candidate = join_components(prefix);
            const auto target_node = destination.find(candidate);
            if (target_node == destination.end()) {
                removal = candidate;
                break;
            }
            if (target_node->second.type != EntryType::Directory) {
                implicit_replacement = true;
                break;
            }
        }
        if (!implicit_replacement && !removal.empty()) {
            state.whiteouts.insert(removal);
        }
    }

    std::vector<std::string> target_directories;
    target_directories.push_back("");
    for (const auto& item : destination) {
        if (item.second.type == EntryType::Directory) {
            target_directories.push_back(item.first);
        }
    }
    std::sort(target_directories.begin(), target_directories.end(),
              [](const std::string& left, const std::string& right) {
                  const std::uint32_t left_depth = path_depth(left);
                  const std::uint32_t right_depth = path_depth(right);
                  if (left_depth != right_depth) {
                      return left_depth < right_depth;
                  }
                  return left < right;
              });

    // Opaque markers are worthwhile when a directory invalidates several
    // lower entries and does not preserve a lower child directory. This keeps
    // the result minimal for the common "replace directory contents" case.
    for (const std::string& directory : target_directories) {
        if (has_opaque_ancestor(state, directory)) {
            continue;
        }
        const std::vector<std::string> children =
            direct_children(source, directory);
        if (children.empty()) {
            continue;
        }

        bool preserves_lower_child = false;
        std::uint32_t absent_children = 0U;
        for (const std::string& child : children) {
            const auto target_child = destination.find(child);
            const auto source_child = source.find(child);
            if (target_child == destination.end()) {
                ++absent_children;
                continue;
            }
            if (target_child->second.type == EntryType::Directory &&
                source_child->second.type == EntryType::Directory) {
                preserves_lower_child = true;
            } else if (target_child->second.type != EntryType::Directory &&
                       source_child->second.type != EntryType::Directory &&
                       metadata_equal(source_child->second,
                                      target_child->second)) {
                preserves_lower_child = true;
            }
        }

        std::uint32_t whiteouts_under = 0U;
        for (const std::string& whiteout : state.whiteouts) {
            if (strict_descendant(whiteout, directory)) {
                ++whiteouts_under;
            }
        }

        if (!preserves_lower_child &&
            (whiteouts_under >= 2U || absent_children >= 2U)) {
            remove_whiteouts_under(state, directory);
            state.opaque_dirs.insert(directory);
            for (const auto& item : source) {
                if (strict_descendant(item.first, directory)) {
                    state.removed.insert(item.first);
                }
            }
        }
    }

    for (const std::string& whiteout : state.whiteouts) {
        for (const auto& item : source) {
            if (same_or_descendant(item.first, whiteout)) {
                state.removed.insert(item.first);
            }
        }
    }

    // Type replacements and non-directory rewrites are implicit subtree
    // deletions.
    for (const auto& item : destination) {
        const auto source_node = source.find(item.first);
        if (source_node == source.end()) {
            continue;
        }
        if (item.second.type != source_node->second.type) {
            if (source_node->second.type == EntryType::Directory) {
                for (const auto& candidate : source) {
                    if (same_or_descendant(candidate.first, item.first)) {
                        state.removed.insert(candidate.first);
                    }
                }
            } else {
                state.removed.insert(item.first);
            }
        } else if (item.second.type != EntryType::Directory &&
                   !metadata_equal(source_node->second, item.second)) {
            state.removed.insert(item.first);
        }
    }

    for (const auto& item : destination) {
        bool inside_opaque = false;
        for (const std::string& directory : state.opaque_dirs) {
            if (strict_descendant(item.first, directory)) {
                inside_opaque = true;
                break;
            }
        }
        const auto source_node = source.find(item.first);
        const bool source_survives =
            source_node != source.end() &&
            state.removed.find(item.first) == state.removed.end();
        if (inside_opaque || !source_survives ||
            !metadata_equal(source_node->second, item.second)) {
            state.forced.insert(item.first);
        }
    }

    std::map<std::uint64_t, std::vector<std::string>> target_groups;
    for (const auto& item : destination) {
        if (item.second.type != EntryType::Directory) {
            target_groups[item.second.inode].push_back(item.first);
        }
    }

    std::map<std::uint64_t, std::vector<std::string>> survivor_groups;
    for (const auto& item : source) {
        if (state.removed.find(item.first) == state.removed.end()) {
            survivor_groups[item.second.inode].push_back(item.first);
        }
    }
    for (auto& item : survivor_groups) {
        std::sort(item.second.begin(), item.second.end());
    }

    std::map<std::string, std::string> hardlink_target;
    for (auto& item : target_groups) {
        std::vector<std::string>& paths = item.second;
        std::sort(paths.begin(), paths.end());

        std::string anchor;
        for (const std::string& path : paths) {
            const auto source_node = source.find(path);
            if (source_node == source.end() ||
                state.removed.find(path) != state.removed.end() ||
                !metadata_equal(source_node->second,
                                destination.at(path))) {
                continue;
            }
            const auto survivor =
                survivor_groups.find(source_node->second.inode);
            if (survivor == survivor_groups.end()) {
                continue;
            }
            if (std::includes(paths.begin(), paths.end(),
                              survivor->second.begin(),
                              survivor->second.end())) {
                anchor = path;
                break;
            }
        }

        if (anchor.empty()) {
            for (const std::string& path : paths) {
                state.forced.insert(path);
            }
            for (std::size_t index = 1U; index < paths.size(); ++index) {
                hardlink_target[paths[index]] = paths.front();
            }
            continue;
        }

        const auto anchor_source = source.find(anchor);
        const std::vector<std::string>& anchor_group =
            survivor_groups.at(anchor_source->second.inode);
        for (const std::string& path : paths) {
            if (!std::binary_search(anchor_group.begin(), anchor_group.end(),
                                    path)) {
                state.forced.insert(path);
                hardlink_target[path] = anchor;
            }
        }
    }

    Layer result;
    for (const std::string& directory : state.opaque_dirs) {
        result.add_opaque(directory);
    }
    for (const std::string& whiteout : state.whiteouts) {
        result.add_whiteout(whiteout);
    }

    std::vector<std::string> directories;
    for (const auto& item : destination) {
        if (item.second.type != EntryType::Directory ||
            state.forced.find(item.first) == state.forced.end()) {
            continue;
        }

        const bool default_metadata =
            item.second.permissions == 0755U && item.second.uid == 0U &&
            item.second.gid == 0U;
        const auto source_node = source.find(item.first);
        const bool source_blocks_implicit_creation =
            source_node != source.end() &&
            (source_node->second.type != EntryType::Directory ||
             !metadata_equal(source_node->second, item.second));
        bool has_materialized_descendant = false;
        for (const auto& candidate : destination) {
            if (candidate.second.type == EntryType::Directory ||
                state.forced.find(candidate.first) == state.forced.end() ||
                !strict_descendant(candidate.first, item.first)) {
                continue;
            }
            has_materialized_descendant = true;
            break;
        }
        if (!default_metadata || source_blocks_implicit_creation ||
            !has_materialized_descendant) {
            directories.push_back(item.first);
        }
    }
    std::sort(directories.begin(), directories.end(),
              [](const std::string& left, const std::string& right) {
                  const std::uint32_t left_depth = path_depth(left);
                  const std::uint32_t right_depth = path_depth(right);
                  if (left_depth != right_depth) {
                      return left_depth < right_depth;
                  }
                  return left < right;
              });
    for (const std::string& directory : directories) {
        const Node& node = destination.at(directory);
        Entry entry;
        entry.path = directory;
        entry.type = EntryType::Directory;
        entry.permissions = node.permissions;
        entry.uid = node.uid;
        entry.gid = node.gid;
        result.entries.push_back(std::move(entry));
    }

    for (const auto& item : destination) {
        const std::string& path = item.first;
        const Node& node = item.second;
        if (node.type == EntryType::Directory ||
            state.forced.find(path) == state.forced.end() ||
            hardlink_target.find(path) != hardlink_target.end()) {
            continue;
        }
        Entry entry;
        entry.path = path;
        entry.type = node.type;
        entry.permissions = node.permissions;
        entry.uid = node.uid;
        entry.gid = node.gid;
        entry.content = node.content;
        entry.link_target = node.symlink_target;
        entry.device_major = node.device_major;
        entry.device_minor = node.device_minor;
        result.entries.push_back(std::move(entry));
    }

    for (const auto& item : hardlink_target) {
        Entry entry;
        entry.path = item.first;
        entry.type = EntryType::Hardlink;
        entry.link_target = item.second;
        result.entries.push_back(std::move(entry));
    }

    return result;
}

}  // namespace oci_vfs

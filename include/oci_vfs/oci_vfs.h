#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oci_vfs {

enum class EntryType : std::uint8_t {
    Regular,
    Directory,
    Symlink,
    Hardlink,
    CharacterDevice,
    BlockDevice,
    Fifo,
};

const char* to_string(EntryType type);

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class PathError : public Error {
public:
    using Error::Error;
};

class PathEscapeError : public PathError {
public:
    using PathError::PathError;
};

class NotFoundError : public Error {
public:
    using Error::Error;
};

class InvalidEntryError : public Error {
public:
    using Error::Error;
};

// A tar-style metadata entry. For ordinary entries, path is a normalized,
// root-relative path. Whiteouts are regular entries named ".wh.<name>" (or use
// Layer::add_whiteout) and opaque directory markers are named
// ".wh..wh..opq" (or use Layer::add_opaque).
struct Entry {
    std::string path;
    EntryType type = EntryType::Regular;
    std::uint32_t permissions = 0644;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::string content;
    std::string link_target;
    std::uint32_t device_major = 0;
    std::uint32_t device_minor = 0;
};

// A materialized node. content_hash is the lowercase SHA-256 digest of content
// (the empty string's digest is used for non-regular nodes). inode is an
// internal hardlink-group identity and is deliberately not part of a
// reproducible tree digest.
struct Node {
    EntryType type = EntryType::Regular;
    std::uint32_t permissions = 0644;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::string content;
    std::string content_hash;
    std::string symlink_target;
    std::uint32_t device_major = 0;
    std::uint32_t device_minor = 0;
    std::uint64_t inode = 0;
};

class Layer {
public:
    std::vector<Entry> entries;

    void add(Entry entry);
    void add_file(std::string path, std::string content,
                  std::uint32_t permissions = 0644, std::uint32_t uid = 0,
                  std::uint32_t gid = 0);
    void add_directory(std::string path, std::uint32_t permissions = 0755,
                       std::uint32_t uid = 0, std::uint32_t gid = 0);
    void add_symlink(std::string path, std::string target,
                     std::uint32_t uid = 0, std::uint32_t gid = 0);
    void add_hardlink(std::string path, std::string target,
                      std::uint32_t uid = 0, std::uint32_t gid = 0);
    void add_character_device(std::string path, std::uint32_t major,
                              std::uint32_t minor,
                              std::uint32_t permissions = 0600,
                              std::uint32_t uid = 0, std::uint32_t gid = 0);
    void add_block_device(std::string path, std::uint32_t major,
                          std::uint32_t minor,
                          std::uint32_t permissions = 0600,
                          std::uint32_t uid = 0, std::uint32_t gid = 0);
    void add_fifo(std::string path, std::uint32_t permissions = 0600,
                  std::uint32_t uid = 0, std::uint32_t gid = 0);
    void add_whiteout(std::string_view path);
    void add_opaque(std::string_view directory);

    // A deterministic digest of the canonical, sorted entry records. This is
    // not a digest of a concrete tar byte stream; it is stable for a given
    // layer description.
    std::string digest() const;
};

class Vfs {
public:
    Vfs() = default;

    static Vfs from_layers(const std::vector<Layer>& layers);
    static Vfs from_layer(const Layer& layer);

    // Applies one layer atomically. Whiteouts affect the state before this
    // layer; entries in this layer always survive its whiteouts.
    void apply(const Layer& layer);

    // Convenience for creating a one-entry layer.
    void add(const Entry& entry);

    // Direct lookup by normalized tree path. Does not follow a final symlink.
    const Node* find(std::string_view path) const;
    const Node& at(std::string_view path) const;
    bool exists(std::string_view path) const;

    // Sorted path -> node view. The root itself is not included.
    std::vector<std::pair<std::string, Node>> entries() const;
    std::size_t size() const noexcept;
    bool empty() const noexcept;
    void clear();

    // POSIX-like path resolution inside the virtual root. Symlink ancestors
    // are followed; follow_final controls the last component. Relative and
    // absolute symlink targets that climb above the virtual root are rejected
    // with PathEscapeError.
    std::string resolve(std::string_view path, bool follow_final = true) const;

    // Canonical digest of the directory tree. Hardlink groups are represented
    // by their path sets, so inode allocation order cannot perturb the digest.
    std::string digest() const;

    // Compares every metadata field, content hash, symlink target, device
    // number, and hardlink partition.
    bool equivalent(const Vfs& other) const;
    std::string first_difference(const Vfs& other) const;

private:
    std::map<std::string, Node> nodes_;
    std::uint64_t next_inode_ = 1;

    void apply_impl(const Layer& layer);
    void insert_node(const Entry& entry, const std::string& path,
                     std::uint64_t inode);
    void erase_subtree(const std::string& path);
    std::string prepare_parent(std::string_view path, bool create_missing);
    std::string resolve_components(std::vector<std::string> components,
                                   bool follow_final,
                                   unsigned symlink_depth) const;
    std::string locate(std::string_view path, bool follow_final) const;
    void make_opaque(const std::string& directory);
    void ensure_directory(const std::string& path);

    friend Layer diff(const Vfs& base, const Vfs& target);
};

// Computes an incremental layer such that applying it to base is equivalent to
// target. Directory removals are represented by the smallest available
// combination of ".wh.<name>" and ".wh..wh..opq" markers.
Layer diff(const Vfs& base, const Vfs& target);

std::string sha256_hex(std::string_view data);

std::string dirname(std::string_view path);
std::string basename(std::string_view path);

}  // namespace oci_vfs

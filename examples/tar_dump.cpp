// tar_dump - command-line front-end for tarstream.
//
// Modes:
//   tar_dump ARCHIVE                 dump entry/slice events
//   tar_dump ARCHIVE --check         parse only, print summary (CI friendly)
//   tar_dump ARCHIVE --list          list entries like tar -tvf
//   tar_dump ARCHIVE --extract DIR   safely extract (sparse-aware) into DIR
//
// Feeding is always streaming; --chunk N controls feed slice size (default
// 65536) and --byte feeds one byte at a time (chunk-independence demo).

#include "tar_stream/tar_stream.hpp"

#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

using namespace tarstream;

namespace {

enum class Mode { Dump, Check, List, Extract };

std::string modeString(std::uint32_t mode) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%c%c%c%c%c%c%c%c%c",
                  (mode & S_IRUSR) ? 'r' : '-', (mode & S_IWUSR) ? 'w' : '-',
                  (mode & S_IXUSR) ? 'x' : '-', (mode & S_IRGRP) ? 'r' : '-',
                  (mode & S_IWGRP) ? 'w' : '-', (mode & S_IXGRP) ? 'x' : '-',
                  (mode & S_IROTH) ? 'r' : '-', (mode & S_IWOTH) ? 'w' : '-',
                  (mode & S_IXOTH) ? 'x' : '-');
    return buffer;
}

void ensureParentDirectories(const std::string& path) {
    std::size_t slash = path.find('/');
    while (slash != std::string::npos) {
        std::string directory = path.substr(0, slash);
        if (!directory.empty()) ::mkdir(directory.c_str(), 0755);  // EEXIST is fine
        slash = path.find('/', slash + 1);
    }
}

void removeExisting(const std::string& path) {
    if (::remove(path.c_str()) != 0 && errno != ENOENT) {
        throw std::runtime_error("cannot remove existing path '" + path + "': " +
                                 std::strerror(errno));
    }
}

class CliHandler : public Handler {
public:
    CliHandler(Mode mode, std::string extract_dir, bool allow_unsafe)
        : mode_(mode), extract_dir_(std::move(extract_dir)), allow_unsafe_(allow_unsafe) {}

    std::size_t entry_count = 0;
    std::uint64_t data_bytes = 0;
    bool end_seen = false;

    void on_entry(const EntryInfo& entry) override {
        ++entry_count;
        current_fd_ = -1;
        current_path_.clear();

        if (mode_ == Mode::List) {
            std::cout << modeString(entry.mode) << ' ' << entry.uid << '/' << entry.gid << ' '
                      << entry.size << ' ' << entry.name;
            if (!entry.linkname.empty()) std::cout << " -> " << entry.linkname;
            if (entry.sparse) std::cout << " [sparse map=" << entry.sparse_map.extents.size() << "]";
            std::cout << '\n';
        } else if (mode_ == Mode::Dump) {
            std::cout << "ENTRY #" << entry_count << " off=" << entry.header_offset
                      << " type=" << static_cast<char>(entry.typeflag ? entry.typeflag : '0')
                      << " mode=" << std::oct << entry.mode << std::dec << " uid=" << entry.uid
                      << " gid=" << entry.gid << " size=" << entry.size
                      << (entry.sparse ? " sparse=1" : "") << " name=" << entry.name;
            if (!entry.linkname.empty()) std::cout << " link=" << entry.linkname;
            std::cout << '\n';
            if (entry.pax_global)
                for (const PaxRecord& record : *entry.pax_global)
                    std::cout << "  GLOBAL PAX " << record.key << "=" << record.value << '\n';
            if (entry.pax_local)
                for (const PaxRecord& record : *entry.pax_local)
                    std::cout << "  LOCAL  PAX " << record.key << "=" << record.value << '\n';
            for (const SparseExtent& extent : entry.sparse_map.extents)
                std::cout << "  SPARSE off=" << extent.offset << " size=" << extent.size << '\n';
        }

        if (mode_ != Mode::Extract) return;
        extractEntry(entry);
    }

    void on_data(const DataSlice& slice) override {
        data_bytes += slice.bytes.size();
        if (mode_ != Mode::Extract || current_fd_ < 0) return;
        const auto* data = reinterpret_cast<const char*>(slice.bytes.data());
        std::size_t written_total = 0;
        while (written_total < slice.bytes.size()) {
            ssize_t written = ::pwrite(current_fd_, data + written_total,
                                       slice.bytes.size() - written_total,
                                       static_cast<off_t>(slice.logical_offset + written_total));
            if (written < 0)
                throw std::runtime_error("pwrite failed: " + std::string(std::strerror(errno)));
            written_total += static_cast<std::size_t>(written);
        }
    }

    void on_entry_end(const EntryInfo& entry) override {
        if (mode_ == Mode::Extract && current_fd_ >= 0) {
            if (entry.sparse && entry.sparse_map.logical_size > 0) {
                if (::ftruncate(current_fd_,
                                 static_cast<off_t>(entry.sparse_map.logical_size)) != 0)
                    throw std::runtime_error("ftruncate failed: " +
                                             std::string(std::strerror(errno)));
            }
            if (::fchmod(current_fd_, static_cast<mode_t>(entry.mode & 07777)) != 0) {
                // Non-fatal on filesystems that do not support permission bits.
            }
            if (::close(current_fd_) != 0)
                throw std::runtime_error("close failed: " + std::string(std::strerror(errno)));
            current_fd_ = -1;
        }
    }

    void on_end() override { end_seen = true; }

private:
    Mode mode_;
    std::string extract_dir_;
    bool allow_unsafe_;
    int current_fd_ = -1;
    std::string current_path_;

    std::string insideDir(const std::string& name) const {
        return extract_dir_ + "/" + name;
    }

    void enforceSafe(const EntryInfo& entry) {
        if (allow_unsafe_) return;
        if (entry.safety.name_absolute || entry.safety.name_has_parent)
            throw std::runtime_error("refusing to extract unsafe entry path '" + entry.name +
                                     "' (use --allow-unsafe to override)");
        if (!entry.linkname.empty() &&
            (entry.safety.link_absolute || entry.safety.link_escapes_root))
            throw std::runtime_error("refusing to extract link '" + entry.name + "' -> '" +
                                     entry.linkname + "' escapes the extraction directory");
    }

    void extractEntry(const EntryInfo& entry) {
        enforceSafe(entry);
        const std::string target = insideDir(entry.name);
        const unsigned type = entry.typeflag;

        if (type == '5') {  // directory
            ensureParentDirectories(target + "/.keep");
            ::mkdir(target.c_str(), static_cast<mode_t>(entry.mode & 07777));
            return;
        }
        if (type == '2') {  // symlink
            ensureParentDirectories(target);
            removeExisting(target);
            if (::symlink(entry.linkname.c_str(), target.c_str()) != 0)
                throw std::runtime_error("symlink('" + entry.linkname + "') failed: " +
                                         std::string(std::strerror(errno)));
            return;
        }
        if (type == '1') {  // hard link to another archive member
            const std::string source = insideDir(entry.linkname);
            ensureParentDirectories(target);
            removeExisting(target);
            if (::link(source.c_str(), target.c_str()) != 0)
                throw std::runtime_error("link('" + source + "','" + target + "') failed: " +
                                         std::string(std::strerror(errno)));
            return;
        }
        if (type == '3' || type == '4' || type == '6') {
            std::cout << "skip special file type=" << static_cast<char>(type) << " " << entry.name
                      << '\n';
            return;
        }
        // Regular ('0' or '\0') and contiguous ('7') files, including sparse.
        ensureParentDirectories(target);
        removeExisting(target);
        current_path_ = target;
        current_fd_ = ::open(target.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (current_fd_ < 0)
            throw std::runtime_error("open('" + target + "') failed: " +
                                     std::string(std::strerror(errno)));
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::string archive_path;
    std::string extract_dir;
    Mode mode = Mode::Dump;
    std::size_t chunk_size = 65536;
    bool byte_feed = false;
    bool allow_unsafe = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need_value = [&](const std::string& flag) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "tar_dump: " << flag << " requires a value\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--help" || arg == "-h") {
            std::cout << "usage: tar_dump ARCHIVE [--check|--list|--extract DIR] "
                         "[--chunk N] [--byte] [--allow-unsafe]\n";
            return 0;
        } else if (arg == "--check") {
            mode = Mode::Check;
        } else if (arg == "--list") {
            mode = Mode::List;
        } else if (arg == "--extract") {
            mode = Mode::Extract;
            extract_dir = need_value(arg);
        } else if (arg == "--chunk") {
            chunk_size = static_cast<std::size_t>(std::stoull(need_value(arg)));
            if (chunk_size == 0) chunk_size = 1;
        } else if (arg == "--byte") {
            byte_feed = true;
        } else if (arg == "--allow-unsafe") {
            allow_unsafe = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "tar_dump: unknown option " << arg << '\n';
            return 2;
        } else if (archive_path.empty()) {
            archive_path = arg;
        } else {
            std::cerr << "tar_dump: unexpected argument " << arg << '\n';
            return 2;
        }
    }

    if (archive_path.empty()) {
        std::cerr << "tar_dump: missing archive path (see --help)\n";
        return 2;
    }

    FILE* file = std::fopen(archive_path.c_str(), "rb");
    if (file == nullptr) {
        std::cerr << "tar_dump: cannot open '" << archive_path << "': "
                  << std::strerror(errno) << '\n';
        return 2;
    }

    CliHandler handler(mode, extract_dir, allow_unsafe);
    Parser parser(handler);
    std::vector<std::uint8_t> buffer(byte_feed ? 1 : chunk_size);

    int exit_code = 0;
    try {
        if (byte_feed) {
            int value;
            while ((value = std::fgetc(file)) != EOF) {
                std::uint8_t byte = static_cast<std::uint8_t>(value);
                if (!parser.feed(&byte, 1)) break;
            }
        } else {
            std::size_t read_count;
            while ((read_count = std::fread(buffer.data(), 1, buffer.size(), file)) > 0) {
                if (!parser.feed(buffer.data(), read_count)) break;
            }
        }
        std::fclose(file);
        if (!parser.finish()) {
            std::cerr << parser.last_error().to_string() << '\n';
            return 1;
        }
    } catch (const std::exception& ex) {
        std::fclose(file);
        std::cerr << "tar_dump: " << ex.what() << '\n';
        return 1;
    }

    if (mode == Mode::Check) {
        std::cout << "OK entries=" << handler.entry_count << " data_bytes="
                  << handler.data_bytes << " end_marker=" << (handler.end_seen ? 1 : 0) << '\n';
    } else if (mode == Mode::Extract) {
        std::cout << "extracted " << handler.entry_count << " entries into " << extract_dir << '\n';
    }
    return exit_code;
}

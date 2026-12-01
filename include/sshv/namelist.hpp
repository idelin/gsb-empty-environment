#ifndef SSHV_NAMELIST_HPP
#define SSHV_NAMELIST_HPP

#include "sshv/byte_io.hpp"
#include "sshv/error.hpp"

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace sshv {

// The ten comma-separated algorithm name-lists carried by SSH_MSG_KEXINIT,
// in RFC 4253 section 7.1 order.
struct AlgorithmLists {
    std::vector<std::string> kex;                    // kex_algorithms
    std::vector<std::string> serverHostKey;          // server_host_key_algorithms
    std::vector<std::string> encryptionClientServer; // encryption_algorithms_client_to_server
    std::vector<std::string> encryptionServerClient; // encryption_algorithms_server_to_client
    std::vector<std::string> macClientServer;        // mac_algorithms_client_to_server
    std::vector<std::string> macServerClient;        // mac_algorithms_server_to_client
    std::vector<std::string> compressionClientServer; // compression_algorithms_client_to_server
    std::vector<std::string> compressionServerClient; // compression_algorithms_server_to_client
    std::vector<std::string> languagesClientServer;  // languages_client_to_server
    std::vector<std::string> languagesServerClient;  // languages_server_to_client

    static constexpr std::size_t kListCount = 10;

    const std::vector<std::string>& listAt(std::size_t index) const;
    std::vector<std::string>& listAt(std::size_t index);
    static const char* listName(std::size_t index);
};

// Split a comma-separated SSH name-list. An empty input yields an empty list.
// Rejects empty tokens and characters outside the SSH name alphabet.
std::vector<std::string> splitNameList(std::string_view encoded);

// Join algorithm names with commas (no spaces, no trailing comma).
std::string joinNameList(const std::vector<std::string>& names);

// Validate the SSH algorithm-name alphabet: letters, digits and '.', '-', '_', '@'.
bool isValidSshName(std::string_view name);

// Read a wire name-list (uint32 length + comma-separated bytes).
Error readNameList(ByteReader& reader, std::vector<std::string>& out);

// Encode a name-list as uint32 length + joined names.
void writeNameList(ByteWriter& writer, const std::vector<std::string>& names);

// Locate a pseudo-algorithm marker inside a name-list.
struct MarkerInfo {
    bool present = false;
    std::size_t index = 0;  // position among the comma-separated names
    bool first = false;     // true when it is the first advertised algorithm
};

MarkerInfo findMarker(const std::vector<std::string>& list, std::string_view marker);
bool containsName(const std::vector<std::string>& list, std::string_view name);

}  // namespace sshv

#endif  // SSHV_NAMELIST_HPP

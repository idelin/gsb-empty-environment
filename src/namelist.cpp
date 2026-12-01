#include "sshv/namelist.hpp"

namespace sshv {

const std::vector<std::string>& AlgorithmLists::listAt(std::size_t index) const {
    return const_cast<AlgorithmLists*>(this)->listAt(index);
}

std::vector<std::string>& AlgorithmLists::listAt(std::size_t index) {
    switch (index) {
        case 0: return kex;
        case 1: return serverHostKey;
        case 2: return encryptionClientServer;
        case 3: return encryptionServerClient;
        case 4: return macClientServer;
        case 5: return macServerClient;
        case 6: return compressionClientServer;
        case 7: return compressionServerClient;
        case 8: return languagesClientServer;
        case 9: return languagesServerClient;
        default: return kex;  // caller guarantees index < kListCount
    }
}

const char* AlgorithmLists::listName(std::size_t index) {
    static const char* const names[kListCount] = {
        "kex_algorithms",
        "server_host_key_algorithms",
        "encryption_algorithms_client_to_server",
        "encryption_algorithms_server_to_client",
        "mac_algorithms_client_to_server",
        "mac_algorithms_server_to_client",
        "compression_algorithms_client_to_server",
        "compression_algorithms_server_to_client",
        "languages_client_to_server",
        "languages_server_to_client",
    };
    return index < kListCount ? names[index] : "unknown";
}

bool isValidSshName(std::string_view name) {
    if (name.empty()) {
        return false;
    }
    for (char c : name) {
        const auto uc = static_cast<unsigned char>(c);
        const bool alnum = (uc >= '0' && uc <= '9') ||
                           (uc >= 'A' && uc <= 'Z') ||
                           (uc >= 'a' && uc <= 'z');
        const bool punctuation = c == '.' || c == '-' || c == '_' || c == '@';
        if (!alnum && !punctuation) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> splitNameList(std::string_view encoded) {
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start <= encoded.size()) {
        const std::size_t comma = encoded.find(',', start);
        const std::string_view token =
            comma == std::string_view::npos ? encoded.substr(start)
                                            : encoded.substr(start, comma - start);
        if (!token.empty()) {
            result.emplace_back(token);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        start = comma + 1;
    }
    return result;
}

std::string joinNameList(const std::vector<std::string>& names) {
    std::string joined;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i != 0) {
            joined.push_back(',');
        }
        joined += names[i];
    }
    return joined;
}

Error readNameList(ByteReader& reader, std::vector<std::string>& out) {
    std::uint32_t length = 0;
    if (!reader.readU32(length)) {
        return Error::KexInitTruncated;
    }
    ByteView encoded;
    if (!reader.readBytes(static_cast<std::size_t>(length), encoded)) {
        return Error::KexInitTruncated;
    }
    const std::vector<std::string> names = splitNameList(std::string_view(
        reinterpret_cast<const char*>(encoded.ptr), encoded.len));

    // Re-encode check: every wire token must be a well-formed SSH name and the
    // split must reproduce exactly the comma-separated encoding (no empty
    // tokens, no stray commas).
    std::size_t expectedTokens = 0;
    for (std::size_t i = 0; i < encoded.len; ++i) {
        if (encoded[i] == static_cast<std::uint8_t>(',')) {
            ++expectedTokens;
        }
    }
    if (encoded.len == 0) {
        if (!names.empty()) {
            return Error::KexInitMalformed;
        }
        out = std::move(names);
        return Error::Ok;
    }
    // Non-empty encoding with N commas yields N+1 tokens.
    if (names.size() != expectedTokens + 1u) {
        return Error::KexInitMalformed;
    }
    for (const std::string& name : names) {
        if (!isValidSshName(name)) {
            return Error::KexInitMalformed;
        }
    }
    out = std::move(names);
    return Error::Ok;
}

void writeNameList(ByteWriter& writer, const std::vector<std::string>& names) {
    const std::string joined = joinNameList(names);
    writer.writeU32(static_cast<std::uint32_t>(joined.size()));
    writer.writeText(joined);
}

MarkerInfo findMarker(const std::vector<std::string>& list, std::string_view marker) {
    MarkerInfo info;
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i] == marker) {
            info.present = true;
            info.index = i;
            info.first = (i == 0);
            return info;
        }
    }
    return info;
}

bool containsName(const std::vector<std::string>& list, std::string_view name) {
    for (const std::string& entry : list) {
        if (entry == name) {
            return true;
        }
    }
    return false;
}

}  // namespace sshv

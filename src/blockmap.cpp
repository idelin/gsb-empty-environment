#include "internal.hpp"

#include <limits>

namespace msixaudit {
namespace detail {

namespace {

bool parse_unsigned_decimal(const std::string& text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }
    std::uint64_t result = 0;
    for (char character : text) {
        if (character < '0' || character > '9') {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(character - '0');
        if (result > (std::numeric_limits<std::uint64_t>::max() - digit) / 10U) {
            return false;
        }
        result = result * 10U + digit;
    }
    value = result;
    return true;
}

bool parse_algorithm(const std::string& method, HashAlgorithm& algorithm) {
    const std::string lowered = ascii_lower(method);
    if (lowered == "sha256" || lowered == "sha-256" ||
        lowered == "http://www.w3.org/2001/04/xmlenc#sha256" ||
        lowered == "https://www.w3.org/2001/04/xmlenc#sha256") {
        algorithm = HashAlgorithm::Sha256;
        return true;
    }
    if (lowered == "sha384" || lowered == "sha-384" ||
        lowered == "http://www.w3.org/2001/04/xmldsig-more#sha384" ||
        lowered == "https://www.w3.org/2001/04/xmldsig-more#sha384") {
        algorithm = HashAlgorithm::Sha384;
        return true;
    }
    if (lowered == "sha512" || lowered == "sha-512" ||
        lowered == "http://www.w3.org/2001/04/xmlenc#sha512" ||
        lowered == "https://www.w3.org/2001/04/xmlenc#sha512") {
        algorithm = HashAlgorithm::Sha512;
        return true;
    }
    return false;
}

}  // namespace

bool parse_block_map(ByteView xml, BlockMap& out, std::string& error) {
    out = BlockMap{};
    XmlElement root;
    if (!parse_xml(xml, root, error)) {
        return false;
    }
    if (root.name != "BlockMap") {
        error = "AppxBlockMap.xml root element is not BlockMap";
        return false;
    }
    const std::string* method = root.attribute("HashMethod");
    if (method == nullptr) {
        error = "BlockMap is missing HashMethod";
        return false;
    }
    if (!parse_algorithm(*method, out.algorithm)) {
        error = "unsupported BlockMap HashMethod (SHA-1 and weaker are forbidden): " +
                *method;
        return false;
    }
    out.hash_method = *method;

    std::map<std::string, std::size_t> names;
    for (const XmlElement& child : root.children) {
        if (child.name != "File") {
            error = "unexpected element inside BlockMap: " + child.name;
            return false;
        }
        const std::string* name_attr = child.attribute("Name");
        const std::string* size_attr = child.attribute("Size");
        const std::string* lfh_attr = child.attribute("LfhSize");
        if (name_attr == nullptr || size_attr == nullptr || lfh_attr == nullptr) {
            error = "BlockMap File requires Name, Size, and LfhSize";
            return false;
        }

        BlockMapFile file;
        file.raw_name = *name_attr;
        std::string decoded_name;
        if (!percent_decode(file.raw_name, decoded_name)) {
            error = "invalid percent escape in BlockMap File Name: " + file.raw_name;
            return false;
        }
        std::string path_error;
        file.normalized_name = normalize_package_path(decoded_name, path_error);
        if (!path_error.empty()) {
            error = std::string("unsafe BlockMap File Name: ") + path_error;
            return false;
        }
        if (!parse_unsigned_decimal(*size_attr, file.size)) {
            error = "invalid BlockMap File Size: " + *size_attr;
            return false;
        }
        if (!parse_unsigned_decimal(*lfh_attr, file.lfh_size)) {
            error = "invalid BlockMap File LfhSize: " + *lfh_attr;
            return false;
        }
        if (!names.insert(std::make_pair(file.normalized_name, out.files.size())).second) {
            error = "duplicate normalized BlockMap File Name: " + file.raw_name;
            return false;
        }

        const std::size_t expected_digest_size = digest_size(out.algorithm);
        for (const XmlElement& block_element : child.children) {
            if (block_element.name != "Block") {
                error = "unexpected element inside BlockMap File: " +
                        block_element.name;
                return false;
            }
            const std::string* hash_attr = block_element.attribute("Hash");
            const std::string* block_size_attr = block_element.attribute("Size");
            if (hash_attr == nullptr || block_size_attr == nullptr) {
                error = "BlockMap Block requires Hash and Size";
                return false;
            }
            BlockMapBlock block;
            if (!decode_base64(*hash_attr, block.digest) ||
                block.digest.size() != expected_digest_size) {
                error = "invalid Base64 block hash length for HashMethod";
                return false;
            }
            if (!parse_unsigned_decimal(*block_size_attr, block.size)) {
                error = "invalid BlockMap Block Size: " + *block_size_attr;
                return false;
            }
            if (block.size == 0U || block.size > 65536U) {
                error = "BlockMap Block Size must be in [1, 65536]";
                return false;
            }
            block.encoded_digest = *hash_attr;
            file.blocks.push_back(std::move(block));
        }

        const std::uint64_t expected_blocks =
            file.size / 65536U + (file.size % 65536U == 0U ? 0U : 1U);
        if (file.blocks.size() != expected_blocks) {
            error = "BlockMap block count does not match File Size for " + file.raw_name;
            return false;
        }
        std::uint64_t sum = 0;
        for (std::size_t index = 0; index < file.blocks.size(); ++index) {
            const std::uint64_t expected_size =
                index + 1U < file.blocks.size() ? 65536U : file.size % 65536U;
            const std::uint64_t normalized_expected =
                expected_size == 0U && !file.blocks.empty() ? 65536U : expected_size;
            if (file.blocks[index].size != normalized_expected) {
                error = "BlockMap 64KB block remainder is inconsistent for " +
                        file.raw_name;
                return false;
            }
            if (sum > std::numeric_limits<std::uint64_t>::max() -
                          file.blocks[index].size) {
                error = "BlockMap block sizes overflow";
                return false;
            }
            sum += file.blocks[index].size;
        }
        if (sum != file.size) {
            error = "BlockMap block sizes do not sum to File Size for " + file.raw_name;
            return false;
        }
        if (file.size != 0U && file.lfh_size < 30U) {
            error = "BlockMap LfhSize is smaller than a ZIP local header";
            return false;
        }
        out.files.push_back(std::move(file));
    }
    return true;
}

}  // namespace detail
}  // namespace msixaudit

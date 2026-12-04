#include "bitcode_guard/bitcode_guard.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: " << argv[0] << " <bitcode-file>\n";
        return 64;
    }

    std::ifstream input(argv[1], std::ios::binary);
    if (!input) {
        std::cerr << "cannot open input file\n";
        return 66;
    }

    std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());

    const bitcode_guard::ParseResult result =
        bitcode_guard::validateBitcode(bytes);

    std::cout << (result.ok ? "ACCEPT" : "REJECT") << ' '
              << bitcode_guard::errorCodeName(result.error) << '\n';
    if (!result.ok) {
        std::cerr << result.errorMessage << " at bit "
                  << result.diagnostic.bitOffset << " depth "
                  << result.diagnostic.depth << '\n';
    }
    std::cout << "container="
              << (result.source.container ==
                          bitcode_guard::SourceInfo::Container::BitcodeWrapper
                      ? "wrapper"
                      : "raw")
              << " bytes=" << result.stats.bitstreamBytes
              << " blocks=" << result.stats.blocksEntered
              << " maxDepth=" << result.stats.maxDepth
              << " localAbbrevs=" << result.stats.localAbbrevsDefined
              << " blockInfoAbbrevs="
              << result.stats.blockInfoAbbrevsDefined
              << " records=" << result.stats.recordsDecoded
              << " arrays=" << result.stats.arrayElementsDecoded
              << " blobs=" << result.stats.blobBytesDecoded << '\n';

    for (const auto& table : result.blockInfoTables) {
        std::cout << "blockinfo block=" << table.blockId
                  << " abbrevs=" << table.abbrevCount << '\n';
    }

    return result.ok ? 0 : 1;
}

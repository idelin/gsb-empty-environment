// Minimal embeddable usage example for the Compact Bijective Index.
#include "cbi/cbi.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

int main() {
    using namespace cbi;

    // Arbitrary binary keys: text, an empty key and keys containing NUL.
    const std::string k1 = "route/user/42";
    const std::string k2("feature\0vector", 14);
    const std::string k3 = "";  // legal empty key
    const std::string k4("\x00\x01\x02 binary", 10);

    std::vector<std::string> storage = {k1, k2, k3, k4};
    std::vector<KeyView> keys;
    for (const std::string& s : storage) {
        keys.push_back(KeyView{
            reinterpret_cast<const std::uint8_t*>(s.data()), s.size()});
    }

    BuildConfig config;
    config.seed = 20261209ULL;       // fixed => reproducible blob
    config.fingerprint_bits = 16;   // optional foreign-key guard

    Index index;
    BuildReport report;
    BuildStatus status = Index::build(keys, config, index, &report);
    if (status != BuildStatus::Ok) {
        std::fprintf(stderr, "build failed: %s\n", status_name(status));
        return 1;
    }

    std::printf("built n=%llu layers=%llu blob=%llu bytes "
                "(mapping %.3f bits/key, total %.3f bits/key with fp16)\n",
                static_cast<unsigned long long>(report.keys),
                static_cast<unsigned long long>(report.layers),
                static_cast<unsigned long long>(report.serialized_bytes),
                report.mapping_bits_per_key, report.total_bits_per_key);

    for (const KeyView& key : keys) {
        std::uint32_t id = 0;
        const bool found = index.lookup(key, &id);
        std::printf("legal key -> found=%d slot=%u (mph=%u)\n", found ? 1 : 0,
                    id, index.map(key));
    }

    const std::string foreign = "route/user/999-unknown";
    std::uint32_t id = 0;
    const bool accepted = index.lookup(
        KeyView{reinterpret_cast<const std::uint8_t*>(foreign.data()),
                foreign.size()},
        &id);
    std::printf("foreign key -> accepted=%d (fp16 rejection expected)\n",
                accepted ? 1 : 0);

    // Serialize / deserialize through the flat blob (e.g. mmap a file).
    std::vector<std::uint8_t> blob = index.blob();
    Index restored;
    if (Index::load(std::move(blob), restored) != BuildStatus::Ok) {
        std::fprintf(stderr, "reload failed\n");
        return 1;
    }
    std::printf("reloaded lookup k1 slot=%u\n",
                restored.map(keys[0]));
    return 0;
}

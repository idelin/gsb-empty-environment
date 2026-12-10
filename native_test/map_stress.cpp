#include "../hftbook/native/hft_core.hpp"

#include <cstdio>
#include <random>
#include <unordered_map>
#include <vector>

int main() {
    hft::FlatMap<uint64_t, int32_t> map;
    map.init(1 << 16);
    std::unordered_map<uint64_t, int32_t> oracle;
    oracle.reserve(200000);

    std::mt19937_64 rng(12345);
    std::vector<uint64_t> live;
    live.reserve(200000);

    setvbuf(stdout, nullptr, _IONBF, 0);
    int failures = 0;

    for (int op = 0; op < 2'000'000; ++op) {
        int action = static_cast<int>(rng() % 4);
        if (action == 0 || action == 1 || oracle.size() < 1000) {
            uint64_t k;
            if (rng() % 2 == 0) {
                k = 1 + (rng() % 300000);
            } else {
                k = 1 + rng() % 1'000'000'000ULL;
            }
            int32_t v = static_cast<int32_t>(k & 0x7fffffff);
            map.put(k, v);
            auto [it, inserted] = oracle.emplace(k, v);
            if (inserted) live.push_back(k);
            else it->second = v;
        } else if (action == 2) {
            if (oracle.empty()) continue;
            size_t idx = rng() % live.size();
            uint64_t k = live[idx];
            map.erase(k);
            oracle.erase(k);
            live[idx] = live.back();
            live.pop_back();
            char err[512];
            if (!map.validate(err, sizeof(err))) {
                std::printf("VALIDATE BAD after erase op=%d key=%llu: %s\n", op,
                            (unsigned long long)k, err);
                failures = 1;
                break;
            }
        } else {
            uint64_t k = 1 + (rng() % 300000);
            int32_t *got = map.find(k);
            auto it = oracle.find(k);
            if ((it == oracle.end()) != (got == nullptr)) {
                std::printf("FIND mismatch key=%llu map=%p oracle=%zu op=%d\n",
                            (unsigned long long)k, (void *)got,
                            it == oracle.end() ? 0 : 1, op);
                char err[512];
                if (!map.validate(err, sizeof(err)))
                    std::printf("VALIDATE: %s\n", err);
                failures = 1;
                break;
            }
        }
        if (op % 10000 == 0) {
            char err[512];
            bool ok = map.validate(err, sizeof(err));
            std::printf("op=%d map_size=%zu cap=%zu oracle=%zu validate=%s %s\n",
                        op, map.size(), map.capacity(), oracle.size(),
                        ok ? "ok" : "BAD", ok ? "" : err);
            if (!ok) {
                failures = 1;
                break;
            }
        }
    }
    if (failures == 0) {
        for (const auto &[k, v] : oracle) {
            int32_t *got = map.find(k);
            if (!got || *got != v) {
                std::printf("FINAL MISS key=%llu\n", (unsigned long long)k);
                failures = 1;
                break;
            }
        }
    }
    std::printf("MAP STRESS %s (size=%zu cap=%zu)\n",
                failures == 0 ? "PASSED" : "FAILED", map.size(),
                map.capacity());
    return failures == 0 ? 0 : 1;
}

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    const int n = argc > 1 ? std::atoi(argv[1]) : 1000000;
    const int len = argc > 2 ? std::atoi(argv[2]) : 64;
    std::mt19937_64 rng(12345);
    std::vector<std::string> keys(n);
    for (auto& s : keys) {
        s.resize(len);
        for (int i = 0; i < len; i += 8) {
            uint64_t v = rng();
            std::memcpy(s.data() + i, &v, std::min(8, len - i));
        }
    }
    std::sort(keys.begin(), keys.end());
    std::vector<uint32_t> lcps(n - 1);
    uint64_t sum = 0;
    for (int i = 0; i + 1 < n; ++i) {
        const auto& a = keys[i];
        const auto& b = keys[i + 1];
        int j = 0;
        while (j < len && a[j] == b[j]) ++j;
        lcps[i] = j;
        sum += j;
    }
    std::vector<uint32_t> stack;
    uint64_t internal = 0;
    for (uint32_t l : lcps) {
        while (!stack.empty() && stack.back() > l) stack.pop_back();
        if (l > 0 && (stack.empty() || stack.back() < l)) {
            stack.push_back(l);
            ++internal;
        }
    }
    std::printf("n=%d len=%d sum_lcp=%llu avg=%.3f internal=%llu leaf_label=%llu\n",
                n, len, (unsigned long long)sum, (double)sum / (n - 1),
                (unsigned long long)internal, (unsigned long long)((uint64_t)len * n - sum));
}

#include <cassert>
#include <cstdint>
#include <cstdio>

struct Request {
    const uint32_t* events;
    const uint64_t* offsets;
    uint64_t sequence_count;
    uint64_t min_support;
    int64_t max_length;
    uint64_t max_gap;
    int gap_enabled;
    int gap_distance_mode;
};

struct OutputPattern {
    uint64_t pattern_length;
    const uint32_t* pattern;
    uint64_t support;
    uint64_t first_position_sum;
    double first_position_mean;
};

struct OutputResult {
    OutputPattern* patterns;
    uint64_t count;
};

extern "C" int seqclosed_mine_u32(const Request*, OutputResult*);
extern "C" void seqclosed_free_result(OutputResult*);
extern "C" const char* seqclosed_last_error(void);

int main() {
    const uint32_t events[] = {0, 1, 2, 0, 1, 2};
    const uint64_t offsets[] = {0, 3, 6};
    Request request{events, offsets, 2, 2, 3, 0, 0, 0};
    OutputResult result{nullptr, 0};
    int rc = seqclosed_mine_u32(&request, &result);
    if (rc != 0) {
        std::fprintf(stderr, "error: %s\n", seqclosed_last_error());
        return 1;
    }
    assert(result.count == 1);
    assert(result.patterns[0].pattern_length == 3);
    assert(result.patterns[0].pattern[0] == 0);
    assert(result.patterns[0].pattern[1] == 1);
    assert(result.patterns[0].pattern[2] == 2);
    assert(result.patterns[0].support == 2);
    assert(result.patterns[0].first_position_sum == 0);
    seqclosed_free_result(&result);
    assert(result.patterns == nullptr);
    assert(result.count == 0);
    std::printf("dylib ABI test passed\n");
    return 0;
}

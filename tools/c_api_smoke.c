/* Minimal host-embedding smoke test for the stable C ABI.
 * Usage: c_api_smoke <vocab.txt> <input.bin>
 * Prints "<id> <start> <end>" per token and exits nonzero on failure. */
#include "bpe/bpe_c.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <vocab> <input>\n", argv[0]);
        return 1;
    }
    char error[512] = {0};
    bpe_vocab* vocab = bpe_vocab_load(argv[1], error, sizeof(error));
    if (!vocab) {
        fprintf(stderr, "vocab load failed: %s\n", error);
        return 2;
    }
    FILE* input = fopen(argv[2], "rb");
    if (!input) {
        fprintf(stderr, "cannot open %s\n", argv[2]);
        return 3;
    }
    fseek(input, 0, SEEK_END);
    long size = ftell(input);
    fseek(input, 0, SEEK_SET);
    unsigned char* data = (unsigned char*)malloc((size_t)size ? (size_t)size : 1);
    if (fread(data, 1, (size_t)size, input) != (size_t)size) {
        fprintf(stderr, "short read\n");
        return 4;
    }
    fclose(input);

    int32_t* ids = NULL;
    uint32_t *starts = NULL, *ends = NULL;
    size_t count = 0;
    int status = bpe_encode_alloc(vocab, data, (size_t)size, &ids, &starts,
                                  &ends, &count);
    if (status != BPE_OK) {
        fprintf(stderr, "encode failed status=%d\n", status);
        return 5;
    }
    printf("version=%s rules=%u tokens=%zu\n", bpe_version(),
           bpe_vocab_rule_count(vocab), count);
    for (size_t i = 0; i < count; ++i) {
        printf("%d %u %u\n", ids[i], starts[i], ends[i]);
    }
    bpe_free(ids);
    bpe_free(starts);
    bpe_free(ends);
    free(data);
    bpe_vocab_free(vocab);
    return 0;
}

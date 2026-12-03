#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

/* Canonical MurmurHash3 x86 32-bit, reference implementation (aappleby/MurmurHash3) */
static uint32_t rotl32(uint32_t x, int r) { return (x << r) | (x >> (32 - r)); }

void MurmurHash3_x86_32(const void *key, int len, uint32_t seed, uint8_t *out) {
    const uint8_t *data = (const uint8_t *)key;
    const int nblocks = len / 4;
    uint32_t h1 = seed;
    const uint32_t c1 = 0xcc9e2d51u;
    const uint32_t c2 = 0x1b873593u;
    const uint32_t *blocks = (const uint32_t *)(const void *)(data + nblocks * 4);
    for (int i = -nblocks; i; i++) {
        uint32_t k1 = blocks[i];
        k1 *= c1; k1 = rotl32(k1, 15); k1 *= c2;
        h1 ^= k1; h1 = rotl32(h1, 13); h1 = h1 * 5 + 0xe6546b64u;
    }
    const uint8_t *tail = (const uint8_t *)(data + nblocks * 4);
    uint32_t k1 = 0;
    switch (len & 3) {
        case 3: k1 ^= (uint32_t)tail[2] << 16; /* fallthrough */
        case 2: k1 ^= (uint32_t)tail[1] << 8;  /* fallthrough */
        case 1: k1 ^= (uint32_t)tail[0];
                k1 *= c1; k1 = rotl32(k1, 15); k1 *= c2; h1 ^= k1;
    }
    h1 ^= (uint32_t)len;
    h1 ^= h1 >> 16; h1 *= 0x85ebca6bu;
    h1 ^= h1 >> 13; h1 *= 0xc2b2ae35u;
    h1 ^= h1 >> 16;
    memcpy(out, &h1, sizeof(h1));
}

int main(void) {
    /* vectors: seed then utf8 string (hex-escaped via argv? use literal utf8) */
    const char *cases[] = {
        "", "0", "1", "2", "3", "a", "b", "c", "foo", "bar", "baz",
        "hello", "Hello, World!", "targetingKey", "user-12345",
        "tenant-acme", "v1.2.3", "1.2.3-beta.1+build.42",
        "caf\xc3\xa9", "na\xc3\xafve", "\xe4\xbd\xa0\xe5\xa5\xbd\xe4\xb8\x96\xe7\x95\x8c",
        "\xf0\x9f\x8e\x89\xf0\x9f\x9a\x80",
        "aaaaaaaaaaaaaaaaaaaa", "aaaaaaaaaaaaaaa", "aaaaaaaaaa", "aaaaaaa", "aaaa", "aaa", "aa"
    };
    int seeds[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    int n = sizeof(cases)/sizeof(cases[0]);
    for (int i = 0; i < n; i++) {
        uint32_t out;
        MurmurHash3_x86_32(cases[i], (int)strlen(cases[i]), 0, (uint8_t*)&out);
        printf("seed=0\tlen=%zu\thash=0x%08x\tdec=%u\tmod100=%u\tpct=%.10f\tbytes=",
               strlen(cases[i]), out, out, out % 100u, (double)out / 4294967296.0 * 100.0);
        const unsigned char *bp = (const unsigned char *)cases[i];
        size_t bl = strlen(cases[i]);
        for (size_t j = 0; j < bl; j++) printf("%02x", bp[j]);
        printf("\n");
    }
    /* seed vector */
    const char *s = "hello";
    uint32_t out;
    MurmurHash3_x86_32(s, (int)strlen(s), 0x9747b28cu, (uint8_t*)&out);
    printf("seed=0x9747b28c\tlen=5\thash=0x%08x\tdec=%u\n", out, out);
    MurmurHash3_x86_32("", 0, 0x9747b28cu, (uint8_t*)&out);
    printf("seed=0x9747b28c\tlen=0\thash=0x%08x\tdec=%u\n", out, out);
    return 0;
}

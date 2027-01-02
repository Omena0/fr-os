/*
 * sha256sum.c - checksums of files.
 */
#include "util.h"
#include <args.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define DIGEST 32
#define BLOCK  64

static bool check, quiet, silent;
static int status;

static const struct arg_option options[] = {
    ARG_FLAG('c', "check", &check, "read sums that this has printed, and compare them"),
    ARG_FLAG(0, "quiet", &quiet, "with -c, nothing about files that are right"),
    ARG_FLAG(0, "status", &silent, "with -c, print nothing, only the exit status"),
    ARG_END
};

static const struct arg_program program = {
    .name = "sha256sum", .operands = "[file...]",
    .summary = "Print the SHA-256 sums of files, or check them.",
    .options = options, .failure = 1,
};

static const uint32_t constants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t rotate(uint32_t x, int n)
{
    return x >> n | x << (32 - n);
}

static void add_block(uint32_t state[8], const uint8_t *block)
{
    uint32_t w[64], v[8];

    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)block[4 * i] << 24 | (uint32_t)block[4 * i + 1] << 16 |
               (uint32_t)block[4 * i + 2] << 8 | block[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];

        w[i] = w[i - 16] + (rotate(a, 7) ^ rotate(a, 18) ^ a >> 3) + w[i - 7] +
               (rotate(b, 17) ^ rotate(b, 19) ^ b >> 10);
    }
    memcpy(v, state, sizeof(v));
    for (int i = 0; i < 64; i++) {
        uint32_t t = v[7] + (rotate(v[4], 6) ^ rotate(v[4], 11) ^ rotate(v[4], 25)) +
                     ((v[4] & v[5]) ^ (~v[4] & v[6])) + constants[i] + w[i];
        uint32_t u = (rotate(v[0], 2) ^ rotate(v[0], 13) ^ rotate(v[0], 22)) +
                     ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));

        memmove(v + 1, v, 7 * sizeof(*v));
        v[4] += t;
        v[0] = t + u;
    }
    for (int i = 0; i < 8; i++)
        state[i] += v[i];
}

static void hash(FILE *file, char text[2 * DIGEST + 1])
{
    uint32_t state[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    uint8_t buf[64 * BLOCK];
    uint64_t total = 0;
    size_t n, blocks;

    /* The last part, with room for a 1 and the length after it. */
    while ((n = fread(buf, 1, sizeof(buf), file)) == sizeof(buf)) {
        for (size_t i = 0; i < n; i += BLOCK)
            add_block(state, buf + i);
        total += n;
    }
    total += n;
    for (size_t i = 0; i + BLOCK <= n; i += BLOCK)
        add_block(state, buf + i);
    memmove(buf, buf + n / BLOCK * BLOCK, n % BLOCK);
    n %= BLOCK;
    blocks = n + 9 > BLOCK ? 2 : 1;
    memset(buf + n, 0, blocks * BLOCK - n);
    buf[n] = 0x80;
    for (int i = 0; i < 8; i++)
        buf[blocks * BLOCK - 1 - (size_t)i] = (uint8_t)(total * 8 >> (8 * i));
    for (size_t i = 0; i < blocks; i++)
        add_block(state, buf + i * BLOCK);
    for (int i = 0; i < 8; i++)
        snprintf(text + 8 * i, 9, "%08x", state[i]);
}

static void print_sum(FILE *file, const char *name)
{
    char text[2 * DIGEST + 1];

    hash(file, text);
    if (!ferror(file))
        printf("%s  %s\n", text, strcmp(name, "standard input") ? name : "-");
}

/* Each line is a sum, two blanks or one and a star, and a name. */
static void check_sums(FILE *list, const char *list_name)
{
    unsigned long wrong = 0, missing = 0, lines = 0;
    char *line = NULL, text[2 * DIGEST + 1];
    size_t size = 0;
    ssize_t length;

    while ((length = getline(&line, &size, list)) > 0) {
        const char *name = line + 2 * DIGEST + 2;
        bool same;
        FILE *file;

        if (line[length - 1] == '\n')
            line[length - 1] = '\0';
        if (strspn(line, "0123456789abcdefABCDEF") != 2 * DIGEST || line[2 * DIGEST] != ' ' ||
            !line[2 * DIGEST + 1] || !*name)
            continue;
        lines++;
        file = fopen(name, "re");
        if (!file) {
            cu_perror("sha256sum", name);
            if (!silent)
                printf("%s: FAILED open or read\n", name);
            missing++;
            continue;
        }
        hash(file, text);
        fclose(file);
        same = !strncasecmp(line, text, 2 * DIGEST);
        wrong += !same;
        if (!silent && !(same && quiet))
            printf("%s: %s\n", name, same ? "OK" : "FAILED");
    }
    free(line);
    if (!lines)
        fprintf(stderr, "sha256sum: %s: there are no sums in it\n", list_name);
    if (wrong && !silent)
        fprintf(stderr, "sha256sum: %lu did not match\n", wrong);
    if (wrong || missing || !lines)
        status = 1;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);

    return cu_each_file("sha256sum", count, argv, check ? check_sums : print_sum) | status;
}

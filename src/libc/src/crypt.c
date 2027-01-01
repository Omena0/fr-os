/*
 * crypt.c - hashes of passwords: SHA-512 (FIPS 180-4), and the method with it that Linux and
 * others use for /etc/shadow, "Unix crypt using SHA-256 and SHA-512" by Ulrich Drepper.
 */
#include <crypt.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

/* --------------------------------------------------------------- SHA-512 ---- */

#define BLOCK   128
#define DIGEST  64

struct sha512 {
    uint64_t state[8];
    uint64_t length;
    uint8_t block[BLOCK];
};

static const uint64_t constants[80] = {
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f, 0xe9b5dba58189dbbc,
    0x3956c25bf348b538, 0x59f111f1b605d019, 0x923f82a4af194f9b, 0xab1c5ed5da6d8118,
    0xd807aa98a3030242, 0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2,
    0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235, 0xc19bf174cf692694,
    0xe49b69c19ef14ad2, 0xefbe4786384f25e3, 0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65,
    0x2de92c6f592b0275, 0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
    0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f, 0xbf597fc7beef0ee4,
    0xc6e00bf33da88fc2, 0xd5a79147930aa725, 0x06ca6351e003826f, 0x142929670a0e6e70,
    0x27b70a8546d22ffc, 0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df,
    0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6, 0x92722c851482353b,
    0xa2bfe8a14cf10364, 0xa81a664bbc423001, 0xc24b8b70d0f89791, 0xc76c51a30654be30,
    0xd192e819d6ef5218, 0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
    0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99, 0x34b0bcb5e19b48a8,
    0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb, 0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3,
    0x748f82ee5defb2fc, 0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
    0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915, 0xc67178f2e372532b,
    0xca273eceea26619c, 0xd186b8c721c0c207, 0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178,
    0x06f067aa72176fba, 0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
    0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc, 0x431d67c49c100d4c,
    0x4cc5d4becb3e42b6, 0x597f299cfc657e2a, 0x5fcb6fab3ad6faec, 0x6c44198c4a475817,
};

static uint64_t rotate(uint64_t x, unsigned n)
{
    return x >> n | x << (64 - n);
}

static void sha512_init(struct sha512 *s)
{
    *s = (struct sha512){ .state = {
        0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
        0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
    } };
}

static void sha512_block(struct sha512 *s)
{
    uint64_t w[80], v[8];

    for (int i = 0; i < 16; i++)
        w[i] = __builtin_bswap64(((const uint64_t *)(const void *)s->block)[i]);
    for (int i = 16; i < 80; i++)
        w[i] = w[i - 16] + w[i - 7] +
               (rotate(w[i - 15], 1) ^ rotate(w[i - 15], 8) ^ w[i - 15] >> 7) +
               (rotate(w[i - 2], 19) ^ rotate(w[i - 2], 61) ^ w[i - 2] >> 6);
    memcpy(v, s->state, sizeof(v));
    for (int i = 0; i < 80; i++) {
        uint64_t e = v[4], a = v[0];
        uint64_t one = v[7] + (rotate(e, 14) ^ rotate(e, 18) ^ rotate(e, 41)) +
                       ((e & v[5]) ^ (~e & v[6])) + constants[i] + w[i];
        uint64_t two = (rotate(a, 28) ^ rotate(a, 34) ^ rotate(a, 39)) +
                       ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));

        memmove(v + 1, v, 7 * sizeof(v[0]));
        v[4] += one;
        v[0] = one + two;
    }
    for (int i = 0; i < 8; i++)
        s->state[i] += v[i];
}

static void sha512_add(struct sha512 *s, const void *data, size_t size)
{
    const uint8_t *from = data;

    while (size--) {
        s->block[s->length++ % BLOCK] = *from++;
        if (s->length % BLOCK == 0)
            sha512_block(s);
    }
}

static void sha512_end(struct sha512 *s, uint8_t out[DIGEST])
{
    uint64_t bits[2] = { 0, __builtin_bswap64(s->length * 8) };
    const uint8_t one = 0x80, zero = 0;

    sha512_add(s, &one, 1);
    while (s->length % BLOCK != BLOCK - sizeof(bits))
        sha512_add(s, &zero, 1);
    sha512_add(s, bits, sizeof(bits));
    for (int i = 0; i < 8; i++)
        s->state[i] = __builtin_bswap64(s->state[i]);
    memcpy(out, s->state, DIGEST);
}

/* ---------------------------------------------------------------- crypt ----- */

#define PREFIX          "$6$"
#define ROUNDS_PREFIX   "rounds="
#define ROUNDS_DEFAULT  5000
#define ROUNDS_MIN      1000
#define ROUNDS_MAX      999999999
#define SALT_MAX        16

static const char letters[] = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

/* As many bytes of the digest as `size`, which starts again when it is at its end. */
static void add_repeated(struct sha512 *s, const uint8_t digest[DIGEST], size_t size)
{
    for (; size > DIGEST; size -= DIGEST)
        sha512_add(s, digest, DIGEST);
    sha512_add(s, digest, size);
}

static void digest_repeated(uint8_t out[DIGEST], const void *data, size_t size, size_t times)
{
    struct sha512 s;

    sha512_init(&s);
    while (times--)
        sha512_add(&s, data, size);
    sha512_end(&s, out);
}

static void hash(const char *password, const char *salt, size_t salt_size, unsigned long rounds,
                 uint8_t out[DIGEST])
{
    size_t size = strlen(password);
    uint8_t p[DIGEST], q[DIGEST];
    struct sha512 s;

    sha512_init(&s);
    sha512_add(&s, password, size);
    sha512_add(&s, salt, salt_size);
    sha512_add(&s, password, size);
    sha512_end(&s, out);

    sha512_init(&s);
    sha512_add(&s, password, size);
    sha512_add(&s, salt, salt_size);
    add_repeated(&s, out, size);
    for (size_t n = size; n; n >>= 1) {
        if (n & 1)
            sha512_add(&s, out, DIGEST);
        else
            sha512_add(&s, password, size);
    }
    sha512_end(&s, out);

    digest_repeated(p, password, size, size);
    digest_repeated(q, salt, salt_size, 16 + out[0]);
    for (unsigned long i = 0; i < rounds; i++) {
        sha512_init(&s);
        if (i & 1)
            add_repeated(&s, p, size);
        else
            sha512_add(&s, out, DIGEST);
        if (i % 3)
            sha512_add(&s, q, salt_size);
        if (i % 7)
            add_repeated(&s, p, size);
        if (i & 1)
            sha512_add(&s, out, DIGEST);
        else
            add_repeated(&s, p, size);
        sha512_end(&s, out);
    }
}

/* The digest in letters of 6 bits. The bytes are in an order of their own. */
static void encode(char *to, const uint8_t digest[DIGEST])
{
    unsigned a = 0, b = 21, c = 42;

    for (int i = 0; i < 21; i++) {
        uint32_t bits = (uint32_t)digest[a] << 16 | (uint32_t)digest[b] << 8 | digest[c];
        unsigned first = a;

        for (int n = 0; n < 4; n++, bits >>= 6)
            *to++ = letters[bits & 63];
        a = b + 1;
        b = c + 1;
        c = first + 1;
    }
    *to++ = letters[digest[63] & 63];
    *to++ = letters[digest[63] >> 6];
    *to = '\0';
}

char *crypt(const char *password, const char *setting)
{
    static char result[128];
    unsigned long rounds = ROUNDS_DEFAULT;
    bool has_rounds = false;
    uint8_t digest[DIGEST];
    const char *salt;
    size_t salt_size;
    int used;

    if (strncmp(setting, PREFIX, strlen(PREFIX))) {
        errno = EINVAL;
        return NULL;
    }
    salt = setting + strlen(PREFIX);
    if (!strncmp(salt, ROUNDS_PREFIX, strlen(ROUNDS_PREFIX))) {
        char *end;

        rounds = strtoul(salt + strlen(ROUNDS_PREFIX), &end, 10);
        if (*end != '$') {
            errno = EINVAL;
            return NULL;
        }
        rounds = rounds < ROUNDS_MIN ? ROUNDS_MIN : rounds > ROUNDS_MAX ? ROUNDS_MAX : rounds;
        has_rounds = true;
        salt = end + 1;
    }
    salt_size = strcspn(salt, "$:\n");
    if (salt_size > SALT_MAX)
        salt_size = SALT_MAX;
    hash(password, salt, salt_size, rounds, digest);
    used = has_rounds ? snprintf(result, sizeof(result), PREFIX ROUNDS_PREFIX "%lu$", rounds)
                      : snprintf(result, sizeof(result), PREFIX);
    used += snprintf(result + used, sizeof(result) - (size_t)used, "%.*s$", (int)salt_size, salt);
    encode(result + used, digest);
    return result;
}

char *crypt_gensalt(const char *prefix, unsigned long rounds, const char *random, int size)
{
    static char result[sizeof(PREFIX ROUNDS_PREFIX) + 24 + SALT_MAX];
    uint8_t own[SALT_MAX / 4 * 3];
    const uint8_t *from = random ? (const uint8_t *)random : own;
    size_t length, usable = random ? (size_t)size : sizeof(own);

    if ((prefix && strcmp(prefix, PREFIX)) || (random && size < 3)) {
        errno = EINVAL;
        return NULL;
    }
    if (!random && getentropy(own, sizeof(own)) < 0)
        return NULL;
    strcpy(result, PREFIX);
    if (rounds)
        sprintf(result + strlen(result), ROUNDS_PREFIX "%lu$", rounds);
    length = strlen(result);
    for (size_t i = 0; i + 3 <= usable && i + 3 <= sizeof(own); i += 3) {
        uint32_t bits = from[i] | (uint32_t)from[i + 1] << 8 | (uint32_t)from[i + 2] << 16;

        for (int n = 0; n < 4; n++, bits >>= 6)
            result[length++] = letters[bits & 63];
    }
    strcpy(result + length, "$");
    return result;
}

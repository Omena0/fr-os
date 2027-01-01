/*
 * random.c - random numbers, from ChaCha20 with a key that changes each time.
 *
 * Each request makes two new keys from the old one: the next one, and one for this request
 * alone. So whoever gets to see the memory of the kernel does not find out what it gave before.
 * The processor adds its own random numbers each time, if it has any, and the time.
 */
#include <cpu_features.h>
#include <export.h>
#include <io.h>
#include <kstring.h>
#include <random.h>
#include <spinlock.h>

#define KEY_WORDS   8
#define BLOCK_WORDS 16
#define BLOCK_SIZE  (BLOCK_WORDS * sizeof(u32))

static spinlock_t lock = SPINLOCK_INIT;
static u32 key[KEY_WORDS];
static bool seeded;

static u32 rotate(u32 x, unsigned n)
{
    return x << n | x >> (32 - n);
}

static void quarter(u32 s[BLOCK_WORDS], unsigned a, unsigned b, unsigned c, unsigned d)
{
    s[a] += s[b], s[d] = rotate(s[d] ^ s[a], 16);
    s[c] += s[d], s[b] = rotate(s[b] ^ s[c], 12);
    s[a] += s[b], s[d] = rotate(s[d] ^ s[a], 8);
    s[c] += s[d], s[b] = rotate(s[b] ^ s[c], 7);
}

/* Block `number` of the stream that the key gives (RFC 8439, without a nonce). */
static void chacha20(const u32 from[KEY_WORDS], u64 number, u32 out[BLOCK_WORDS])
{
    u32 start[BLOCK_WORDS] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 };

    memcpy(start + 4, from, KEY_WORDS * sizeof(u32));
    start[12] = (u32)number;
    start[13] = (u32)(number >> 32);
    memcpy(out, start, BLOCK_SIZE);
    for (int i = 0; i < 10; i++) {
        quarter(out, 0, 4, 8, 12);
        quarter(out, 1, 5, 9, 13);
        quarter(out, 2, 6, 10, 14);
        quarter(out, 3, 7, 11, 15);
        quarter(out, 0, 5, 10, 15);
        quarter(out, 1, 6, 11, 12);
        quarter(out, 2, 7, 8, 13);
        quarter(out, 3, 4, 9, 14);
    }
    for (unsigned i = 0; i < BLOCK_WORDS; i++)
        out[i] += start[i];
}

static u64 from_processor(void)
{
    u64 value = 0;
    bool ok = false;

    if (cpu_has(CPU_FEATURE_RDRAND))
        for (int i = 0; i < 10 && !ok; i++)
            __asm__ volatile("rdrand %0; setc %1" : "=r"(value), "=qm"(ok) : : "cc");
    return ok ? value : 0;
}

/* The helpers below are called with the lock. */
static void mix(u64 value)
{
    u32 block[BLOCK_WORDS];

    key[0] ^= (u32)value;
    key[1] ^= (u32)(value >> 32);
    chacha20(key, 0, block);
    memcpy(key, block, sizeof(key));
}

/* How long the same work takes is never quite the same. That is all there is on a processor
 * without random numbers. */
static void seed(void)
{
    for (int i = 0; i < 64; i++)
        mix(from_processor() ^ rdtsc());
    seeded = true;
}

static void wipe(void *memory, size_t size)
{
    memset(memory, 0, size);
    __asm__ volatile("" : : "r"(memory) : "memory");    /* so that it is not left out */
}

void random_bytes(void *buf, size_t size)
{
    u32 block[BLOCK_WORDS], own[KEY_WORDS];
    u64 flags = spinlock_irqsave(&lock);
    u8 *to = buf;

    if (!seeded)
        seed();
    for (unsigned i = 0; i < KEY_WORDS; i += 4) {
        u64 value = from_processor();

        key[i] ^= (u32)value;
        key[i + 1] ^= (u32)(value >> 32);
    }
    key[2] ^= (u32)rdtsc();
    chacha20(key, 0, block);
    memcpy(key, block, sizeof(key));
    memcpy(own, block + KEY_WORDS, sizeof(own));
    spinlock_unlock_irqrestore(&lock, flags);

    for (u64 number = 0; size; number++) {
        size_t part = MIN(size, BLOCK_SIZE);

        chacha20(own, number, block);
        memcpy(to, block, part);
        to += part;
        size -= part;
    }
    wipe(own, sizeof(own));
    wipe(block, sizeof(block));
}
EXPORT_SYMBOL(random_bytes);

u64 random_u64(void)
{
    u64 value;

    random_bytes(&value, sizeof(value));
    return value;
}

void random_add(u64 value)
{
    u64 flags = spinlock_irqsave(&lock);

    mix(value ^ rdtsc());
    spinlock_unlock_irqrestore(&lock, flags);
}

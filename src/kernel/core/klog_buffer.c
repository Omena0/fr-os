/*
 * klog_buffer.c - a ring with the last messages of the kernel.
 *
 * Records have different sizes, and one is never divided: what does not fit before the end of
 * the ring is skipped. A new record replaces as many of the oldest as it needs.
 */
#include <klog_buffer.h>
#include <kstring.h>
#include <spinlock.h>

#define RING_BYTES (128 * 1024)
#define ALIGNMENT  8

struct record {
    u32 size;                   /* of all of it. 0: the next one is at the start of the ring */
    u16 level, cpu;
    u64 number, time;
    char subsystem[KLOG_SUBSYSTEM_MAX];
    char text[];
};

static u8 ring[RING_BYTES] __aligned(ALIGNMENT);
static u32 first, end;          /* where the oldest record is, and where the next one goes */
static u64 first_number, next_number;
static spinlock_t lock = SPINLOCK_INIT;
static bool news;

struct wait_queue klog_readers = WAIT_QUEUE_INIT(klog_readers);

static struct record *record_at(u32 at)
{
    return (struct record *)(ring + at);
}

/* There is no room for a header after the last record, or it says that there is none. */
static u32 skip_gap(u32 at)
{
    return RING_BYTES - at < sizeof(struct record) || !record_at(at)->size ? 0 : at;
}

static void drop_first(void)
{
    first += record_at(first)->size;
    first_number++;
    if (first_number < next_number)
        first = skip_gap(first);
}

/* Find `size` bytes behind the last record. */
static u32 make_room(u32 size)
{
    u32 at = end;

    if (RING_BYTES - at < size) {
        /* The rest of the ring belongs to nobody, once the old records in it are gone. */
        while (first_number < next_number && first >= at)
            drop_first();
        if (RING_BYTES - at >= sizeof(struct record))
            record_at(at)->size = 0;
        at = 0;
    }
    while (first_number < next_number && first >= at && first < at + size)
        drop_first();
    if (first_number == next_number)
        first = at;
    return at;
}

void klog_store(klog_level_t level, u32 cpu, u64 time, const char *subsystem, const char *text)
{
    size_t length = strnlen(text, KLOG_TEXT_MAX - 1);
    u32 size = (u32)ALIGN_UP(sizeof(struct record) + length + 1, ALIGNMENT);
    u64 flags = spinlock_irqsave(&lock);
    struct record *r;
    u32 at = make_room(size);

    r = record_at(at);
    *r = (struct record){ .size = size, .level = (u16)level, .cpu = (u16)cpu,
                          .number = next_number++, .time = time };
    strlcpy(r->subsystem, subsystem ? subsystem : "?", sizeof(r->subsystem));
    memcpy(r->text, text, length);
    r->text[length] = '\0';
    end = at + size;
    news = true;
    spinlock_unlock_irqrestore(&lock, flags);
}

bool klog_fetch(u64 number, struct klog_entry *out)
{
    u64 flags = spinlock_irqsave(&lock);
    bool found = number < next_number;
    u32 at = first;

    if (found) {
        for (u64 i = first_number; i < number; i++)
            at = skip_gap(at + record_at(at)->size);
        out->number = record_at(at)->number;
        out->time = record_at(at)->time;
        out->cpu = record_at(at)->cpu;
        out->level = record_at(at)->level;
        memcpy(out->subsystem, record_at(at)->subsystem, sizeof(out->subsystem));
        strlcpy(out->text, record_at(at)->text, sizeof(out->text));
    }
    spinlock_unlock_irqrestore(&lock, flags);
    return found;
}

u64 klog_next_number(void)
{
    return __atomic_load_n(&next_number, __ATOMIC_ACQUIRE);
}

void klog_break_lock(void)
{
    spinlock_init(&lock);
}

void klog_tick(void)
{
    if (__atomic_exchange_n(&news, false, __ATOMIC_ACQ_REL))
        wait_queue_wake(&klog_readers);
}

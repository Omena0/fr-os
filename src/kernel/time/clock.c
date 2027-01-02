/*
 * clock.c — monotonic and wall-clock time.
 *
 * Wall clock: the MC146818-compatible CMOS RTC. It is the only time-of-day
 * source on a PC, and QEMU programs it from the host clock at machine reset
 * (base=utc by default), so it is a real Unix timestamp rather than an
 * arbitrary epoch. The value is read once, after the boot-time port I/O is
 * safe, and the rest of the kernel works from a monotonic counter.
 *
 * Monotonic: the TSC when the CPU feature probe measured its frequency. The
 * measurement is done against the PIT (see cpu_features), so the timebase is
 * traceable to the PIT's 1.193182 MHz oscillator; the TSC only supplies the
 * resolution. TSC is not advertised invariant on this QEMU, but it is a
 * constant-rate counter under both TCG and KVM, which is what the conversion
 * assumes. If no frequency was measured, ticks (10 ms) remain the source.
 */
#include <export.h>
#include <types.h>
#include <io.h>
#include <stdbool.h>
#include <cpu_features.h>
#include <sched.h>
#include <klog.h>
#include <ktime.h>

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71

/* CMOS register numbers. */
#define RTC_SECONDS  0x00
#define RTC_MINUTES  0x02
#define RTC_HOURS    0x04
#define RTC_DAY      0x07
#define RTC_MONTH    0x08
#define RTC_YEAR     0x09
#define RTC_STATUS_A 0x0A
#define RTC_STATUS_B 0x0B
#define RTC_CENTURY  0x32

struct rtc_fields {
    u8 sec, min, hour, day, month, year, century, status_b;
};

static u64 tsc_base;
static u64 pit_base_ns;
static u64 realtime_base_ns;
static bool rtc_valid;

static u8 cmos_read(u8 reg)
{
    outb(CMOS_ADDR, reg);
    return inb(CMOS_DATA);
}

/* Bit 7 of status A is the update-in-progress flag: the registers must not be
 * read while it is set or a field can be torn between two updates. */
static bool rtc_quiescent(void)
{
    for (unsigned i = 0; i < 100000; i++)
        if (!(cmos_read(RTC_STATUS_A) & 0x80))
            return true;
    return false;
}

static bool rtc_snapshot(struct rtc_fields *f)
{
    if (!rtc_quiescent())
        return false;
    f->sec = cmos_read(RTC_SECONDS);
    f->min = cmos_read(RTC_MINUTES);
    f->hour = cmos_read(RTC_HOURS);
    f->day = cmos_read(RTC_DAY);
    f->month = cmos_read(RTC_MONTH);
    f->year = cmos_read(RTC_YEAR);
    f->century = cmos_read(RTC_CENTURY);
    f->status_b = cmos_read(RTC_STATUS_B);
    return true;
}

static bool rtc_same(const struct rtc_fields *a, const struct rtc_fields *b)
{
    return a->sec == b->sec && a->min == b->min && a->hour == b->hour &&
           a->day == b->day && a->month == b->month && a->year == b->year &&
           a->century == b->century;
}

static u8 bcd_to_bin(u8 v)
{
    return (u8)((v & 0x0F) + ((v >> 4) * 10));
}

/* Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant). */
static s64 days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3u : 9u)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;

    return (s64)era * 146097 + (s64)doe - 719468;
}

static bool rtc_unix_seconds(u64 *out)
{
    struct rtc_fields a, b;

    /* Two identical reads mean no update happened in between. */
    for (unsigned attempt = 0; attempt < 8; attempt++) {
        if (!rtc_snapshot(&a) || !rtc_snapshot(&b))
            return false;
        if (rtc_same(&a, &b))
            break;
        if (attempt == 7)
            return false;
    }

    bool binary = (a.status_b & 0x04) != 0;
    bool hour24 = (a.status_b & 0x02) != 0;
    u8 sec = a.sec, min = a.min, hour = a.hour;
    u8 day = a.day, month = a.month, year = a.year, century = a.century;

    if (!hour24) {
        bool pm = (hour & 0x80) != 0;
        hour &= 0x7F;
        if (!binary)
            hour = bcd_to_bin(hour);
        if (pm && hour < 12)
            hour = (u8)(hour + 12);
        if (!pm && hour == 12)
            hour = 0;
    } else if (!binary) {
        hour = bcd_to_bin(hour);
    }

    if (!binary) {
        sec = bcd_to_bin(sec);
        min = bcd_to_bin(min);
        day = bcd_to_bin(day);
        month = bcd_to_bin(month);
        year = bcd_to_bin(year);
        if (century != 0x00 && century != 0xFF)
            century = bcd_to_bin(century);
    }

    int full_year;
    if (century != 0x00 && century != 0xFF)
        full_year = (int)century * 100 + year;
    else
        full_year = (year < 70 ? 2000 : 1900) + year;

    if (month < 1 || month > 12 || day < 1 || day > 31 ||
        hour > 23 || min > 59 || sec > 60)
        return false;

    u64 days = (u64)days_from_civil(full_year, month, day);
    *out = days * 86400ull + (u64)hour * 3600ull + (u64)min * 60ull + sec;
    return true;
}

void ktime_init(void)
{
    u64 unix_seconds = 0;

    tsc_base = rdtsc();
    pit_base_ns = sched_now_ns();

    if (rtc_unix_seconds(&unix_seconds)) {
        realtime_base_ns = unix_seconds * NSEC_PER_SEC;
        rtc_valid = true;
    }

    klog_emit(KLOG_INFO, "time",
              "rtc %llu unix s (%s), clocksource tsc %llu kHz",
              (unsigned long long)unix_seconds, rtc_valid ? "utc" : "unreadable",
              (unsigned long long)cpu_features.tsc_khz);
}

u64 ktime_cycles(void)
{
    return cpu_features.tsc_khz ? rdtsc_unordered() : sched_now_ns();
}

u64 ktime_cycles_to_ns(u64 cycles)
{
    u64 khz = cpu_features.tsc_khz;

    return khz ? cycles / khz * 1000000ull + cycles % khz * 1000000ull / khz : cycles;
}

u64 ktime_mono_ns(void)
{
    u64 khz = cpu_features.tsc_khz;

    return khz ? ktime_cycles_to_ns(rdtsc() - tsc_base) : sched_now_ns() - pit_base_ns;
}
EXPORT_SYMBOL(ktime_mono_ns);

/* Rounded up, so that ktime_mono_ns() is not less than `ns` then. */
u64 ktime_mono_to_tsc(u64 ns)
{
    u64 khz = cpu_features.tsc_khz;

    if (ns > NSEC_PER_SEC * NSEC_PER_SEC)
        return ~0ull;
    return tsc_base + ns / 1000000 * khz + (ns % 1000000 * khz + 999999) / 1000000;
}

u64 ktime_realtime_ns(void)
{
    u64 mono = ktime_mono_ns();

    return rtc_valid ? realtime_base_ns + mono : mono;
}

bool clock_is_valid(int clock)
{
    switch (clock) {
    case CLOCK_REALTIME:
    case CLOCK_MONOTONIC:
    case CLOCK_MONOTONIC_RAW:   /* nothing adjusts the clock */
    case CLOCK_BOOTTIME:        /* nothing suspends the system */
        return true;
    default:
        return false;
    }
}

u64 clock_now(int clock)
{
    return clock == CLOCK_REALTIME ? ktime_realtime_ns() : ktime_mono_ns();
}

u64 clock_to_mono(int clock, u64 ns)
{
    u64 base = clock == CLOCK_REALTIME && rtc_valid ? realtime_base_ns : 0;

    return ns > base ? ns - base : 0;
}

u64 ktime_deadline(u64 ns)
{
    u64 now = ktime_mono_ns();

    return ns > ~0ull - now ? ~0ull : now + ns;
}

static u64 seconds_to_ns(u64 sec, u64 ns)
{
    return sec >= ~0ull / NSEC_PER_SEC ? ~0ull : sec * NSEC_PER_SEC + ns;
}

bool timespec_to_ns(const struct timespec *ts, u64 *ns)
{
    if (ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= (s64)NSEC_PER_SEC)
        return false;
    *ns = seconds_to_ns((u64)ts->tv_sec, (u64)ts->tv_nsec);
    return true;
}

bool timeval_to_ns(const struct timeval *tv, u64 *ns)
{
    if (tv->tv_sec < 0 || tv->tv_usec < 0 || tv->tv_usec >= 1000000)
        return false;
    *ns = seconds_to_ns((u64)tv->tv_sec, (u64)tv->tv_usec * 1000);
    return true;
}

struct timespec ns_to_timespec(u64 ns)
{
    return (struct timespec){ .tv_sec = (s64)(ns / NSEC_PER_SEC),
                              .tv_nsec = (s64)(ns % NSEC_PER_SEC) };
}

struct timeval ns_to_timeval(u64 ns)
{
    return (struct timeval){ .tv_sec = (s64)(ns / NSEC_PER_SEC),
                             .tv_usec = (s64)(ns % NSEC_PER_SEC / 1000) };
}

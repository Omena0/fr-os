/*
 * uapi/timex.h - making the clock go faster or slower (clock_adjtime(2)). The layout and the
 * numbers are those of Linux.
 */
#ifndef UAPI_TIMEX_H
#define UAPI_TIMEX_H

#include <uapi/syscall.h>

struct timex {
    unsigned int modes;         /* ADJ_*: what to change */
    long offset;                /* us, with ADJ_OFFSET_SINGLESHOT */
    long freq;                  /* 1/65536 of a millionth; more is faster */
    long maxerror, esterror;    /* us; only kept for others to read */
    int  status;                /* STA_* */
    long constant;
    long precision;             /* us */
    long tolerance;             /* the highest freq */
    struct timeval time;        /* now; with STA_NANO, tv_usec is in ns */
    long tick;                  /* us for each 10 ms of the clock */
    long ppsfreq, jitter;       /* from here on for hardware that there is not: 0 */
    int  shift;
    long stabil, jitcnt, calcnt, errcnt, stbcnt;
    int  tai;                   /* seconds that TAI is ahead of UTC */
    int  reserved[11];
};

#define ADJ_OFFSET            0x0001    /* not supported */
#define ADJ_FREQUENCY         0x0002
#define ADJ_MAXERROR          0x0004
#define ADJ_ESTERROR          0x0008
#define ADJ_STATUS            0x0010
#define ADJ_TIMECONST         0x0020    /* not supported */
#define ADJ_TAI               0x0080
#define ADJ_SETOFFSET         0x0100    /* add `time` to the clock at once */
#define ADJ_MICRO             0x1000
#define ADJ_NANO              0x2000
#define ADJ_TICK              0x4000
/* Alone: make up for `offset` us bit by bit, and return what was left of the last time. */
#define ADJ_OFFSET_SINGLESHOT 0x8001
#define ADJ_OFFSET_SS_READ    0xa001    /* only return it */

#define STA_UNSYNC 0x0040               /* nobody has said that the clock is right */
#define STA_NANO   0x2000               /* read only: see ADJ_NANO */

/* What the call returns. */
#define TIME_OK    0
#define TIME_ERROR 5                    /* STA_UNSYNC */

#endif /* UAPI_TIMEX_H */

/*
 * sys/timex.h - making the clock go faster or slower (adjtimex(2)).
 */
#ifndef SYS_TIMEX_H
#define SYS_TIMEX_H

#include <time.h>
#include <uapi/timex.h>

#ifdef __cplusplus
extern "C" {
#endif

/* They return TIME_OK or TIME_ERROR, or -1 with errno. */
int adjtimex(struct timex *tx);
int clock_adjtime(clockid_t clock, struct timex *tx);
int ntp_adjtime(struct timex *tx);

#ifdef __cplusplus
}
#endif

#endif /* SYS_TIMEX_H */

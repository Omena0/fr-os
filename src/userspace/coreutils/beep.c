/*
 * beep.c - play a tone.
 */
#include "util.h"
#include <audio.h>
#include <errno.h>
#include <args.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static unsigned long now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long)t.tv_sec * 1000 + (unsigned long)t.tv_nsec / 1000000;
}

static long hertz = 440, length = 300, rate = 22050;

static const struct arg_option options[] = {
    ARG_NUMBER('f', "frequency", &hertz, "HERTZ", "how high it is"),
    ARG_NUMBER('l', "length", &length, "MS", "how long, in milliseconds"),
    ARG_NUMBER('r', "rate", &rate, "N", "samples for each second"),
    ARG_END
};

static const struct arg_program program = {
    .name = "beep",
    .summary = "Play a tone.",
    .options = options, .max = -1, .failure = 1,
};

int main(int argc, char **argv)
{
    unsigned long phase = 0, total, at = 0, start;
    unsigned char samples[512];
    size_t have = 0, done = 0;

    args_parse(&program, argc, &argv);
    if (!hertz || !length || !rate || rate > 192000)
        args_fail(&program, "there is no such tone");
    if (audio_set_format((unsigned)rate) < 0) {
        cu_perror("beep", "rate");
        return 1;
    }
    /* The card starts once it has enough, and plays from its buffer. So go on with silence
     * until the tone is over. */
    total = (unsigned long)rate * (unsigned long)length / 1000;
    start = now_ms();
    while (now_ms() - start < (unsigned long)length + 200) {
        ssize_t n;

        if (done == have) {
            for (have = 0; have < sizeof(samples); have++, at++) {
                samples[have] = at >= total ? 128 : phase < (unsigned long)rate / 2 ? 176 : 80;
                phase = (phase + (unsigned long)hertz) % (unsigned long)rate;
            }
            done = 0;
        }
        n = audio_write(samples + done, have - done);
        if (n < 0) {
            cu_perror("beep", NULL);
            return 1;
        }
        done += (size_t)n;
        if (!n)
            usleep(10000);
    }
    audio_stop();
    return 0;
}

/*
 * beep.c - play a tone: beep [-f hertz] [-l milliseconds] [-r samples per second]
 */
#include "util.h"
#include <audio.h>
#include <errno.h>
#include <getopt.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static unsigned long now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long)t.tv_sec * 1000 + (unsigned long)t.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
    unsigned hertz = 440, length = 300, rate = 22050, phase = 0;
    unsigned long total, at = 0, start;
    unsigned char samples[512];
    size_t have = 0, done = 0;
    int c;

    while ((c = getopt(argc, argv, "f:l:r:")) != -1) {
        int value = optarg ? atoi(optarg) : 0;

        if (value <= 0 || c == '?') {
            fprintf(stderr, "usage: beep [-f hertz] [-l milliseconds] [-r rate]\n");
            return 1;
        }
        *(c == 'f' ? &hertz : c == 'l' ? &length : &rate) = (unsigned)value;
    }
    if (audio_set_format(rate) < 0) {
        cu_perror("beep", "rate");
        return 1;
    }
    /* The card starts once it has enough, and plays from its buffer. So go on with silence
     * until the tone is over. */
    total = (unsigned long)rate * length / 1000;
    start = now_ms();
    while (now_ms() - start < length + 200) {
        ssize_t n;

        if (done == have) {
            for (have = 0; have < sizeof(samples); have++, at++) {
                samples[have] = at >= total ? 128 : phase < rate / 2 ? 176 : 80;
                phase = (phase + hertz) % rate;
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

/*
 * gfx_sound_test.c — graphics + sound test
 */

#include <errno.h>
#include <fcntl.h>
#include <gfx.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <audio.h>
#include <sound.h>

static struct gfx_canvas canvas;

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(void)
{
    int old_flags;
    long start = now_ms();
    unsigned long frame = 0;

    if (gfx_open(&canvas) < 0) {
        return 1;
    }
    if (gfx_claim_screen() < 0) {
        gfx_close(&canvas);
        return 1;
    }

    uint32_t color = gfx_rgb(&canvas, 14, 16, 22);

    old_flags = fcntl(0, F_GETFL, 0);
    if (old_flags >= 0)
        fcntl(0, F_SETFL, old_flags | O_NONBLOCK);

    // Sound init
    static const sound_note_t notes[] = {
        {440, 110, 250},
        {523, 131, 250},
        {659, 165, 250},
        {784, 196, 250},
    };
    sound_init(22050);
    sound_play(notes, sizeof(notes) / sizeof(notes[0]), true);

    while (now_ms() - start < 15000) {
        long elapsed = now_ms() - start;
        int max_x = (int)canvas.width - 40;
        int x = 0;

        if (max_x > 0) {
            long travel = elapsed * 720 / 1000;
            long cycle = (long)max_x * 2;
            long phase = travel % cycle;
            x = (int)(phase <= max_x ? phase : cycle - phase);
        }

        gfx_clear(&canvas, color);
        gfx_fill_rect(&canvas, x, (int)canvas.height / 2 - 20, 40, 40,
                      gfx_rgb(&canvas, 255, 100, 100));

        if (gfx_present(&canvas) < 0)
            break;
        printf("gfx_sound_test: frame=%lu x=%d\n", frame++, x);

        struct timespec ts = { 0, 16 * 1000000L };
        nanosleep(&ts, NULL);
    }

    sound_stop();
    gfx_claim_screen_release();
    gfx_close(&canvas);
    if (old_flags >= 0)
        fcntl(0, F_SETFL, old_flags);
    return 0;
}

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
    long last = now_ms();
    int frame = 0;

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

    while (frame < 600) {
        long now = now_ms();
        int elapsed = (int)(now - last);
        last = now;

        gfx_clear(&canvas, color);
        
        int x = (frame * 2) % canvas.width;
        gfx_fill_rect(&canvas, x, canvas.height / 2 - 20, 40, 40, 
                      gfx_rgb(&canvas, 255, 100, 100));
        
        int present_rc = gfx_present(&canvas);
        if (present_rc < 0) {
            break;
        }

        frame++;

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
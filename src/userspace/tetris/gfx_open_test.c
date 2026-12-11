/*
 * gfx_open_test.c — test just gfx_open
 */

#include <errno.h>
#include <fcntl.h>
#include <gfx.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct gfx_canvas canvas;

int main(void)
{
    int old_flags;

    if (gfx_open(&canvas) < 0) {
        return 1;
    }
    
    // Don't claim screen, just open and close
    gfx_close(&canvas);
    return 0;
}
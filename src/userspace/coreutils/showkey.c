/*
 * showkey.c - show what the keyboard sends, and where the mouse is.
 *
 * Each line has what came at once, as C would write it, or the place of the mouse in pixels,
 * its buttons, and how far the wheel has turned.
 */
#include <ctype.h>
#include <args.h>
#include <kbd.h>
#include <mouse.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define CTRL_D 0x04

static void show_keys(const unsigned char *keys, ssize_t count)
{
    printf("keys \"");
    for (ssize_t i = 0; i < count; i++) {
        if (keys[i] == '\n')
            printf("\\n");
        else if (keys[i] == '\033')
            printf("\\e");
        else if (isprint(keys[i]))
            putchar(keys[i]);
        else
            printf("\\x%02x", keys[i]);
    }
    printf("\"\n");
}

static void show_mouse(const struct mouse_state *m)
{
    printf("mouse %d,%d of %u,%u buttons %c%c%c wheel %d\n", m->x, m->y, m->pixel_width,
           m->pixel_height, m->buttons & 1 ? 'L' : '-', m->buttons & 4 ? 'M' : '-',
           m->buttons & 2 ? 'R' : '-', (int16_t)m->wheel);
}

static bool mouse;

static const struct arg_option options[] = {
    ARG_FLAG('m', "mouse", &mouse, "and what the mouse does"),
    ARG_END
};

static const struct arg_program program = {
    .name = "showkey",
    .summary = "Show what the keyboard sends, until ^D.",
    .options = options, .max = -1,
};

int main(int argc, char **argv)
{
    struct mouse_state now, before;
    struct termios saved;
    unsigned char keys[64];

    args_parse(&program, argc, &argv);
    if (kbd_poll_mode(&saved) < 0) {
        perror("showkey");
        return 1;
    }
    memset(&before, 0, sizeof(before));
    printf("press keys, and ^D to stop\n");
    for (;;) {
        ssize_t count = read(0, keys, sizeof(keys));

        if (count > 0) {
            show_keys(keys, count);
            if (memchr(keys, CTRL_D, (size_t)count))
                break;
        }
        if (mouse && mouse_get(&now) >= 0 && memcmp(&now, &before, sizeof(now))) {
            show_mouse(&now);
            before = now;
        }
        fflush(stdout);
        usleep(10000);
    }
    tcsetattr(0, TCSANOW, &saved);
    return 0;
}

/*
 * showkey.c - show what the keyboard sends, and where the mouse is.
 *
 * usage: showkey [-m]
 *
 * Each line has what came at once, as C would write it. With -m, there are also lines for
 * the mouse: its place in pixels, the buttons, and how far the wheel has turned. ^D ends it.
 */
#include <ctype.h>
#include <getopt.h>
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

int main(int argc, char **argv)
{
    bool mouse = false;
    struct mouse_state now, before;
    struct termios saved;
    unsigned char keys[64];
    int option;

    while ((option = getopt(argc, argv, "m")) != -1) {
        if (option != 'm') {
            fprintf(stderr, "usage: showkey [-m]\n");
            return 2;
        }
        mouse = true;
    }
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

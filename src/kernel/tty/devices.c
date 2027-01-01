/*
 * devices.c - the names of terminals in /dev.
 */
#include <devfs.h>
#include <module.h>
#include <process.h>
#include <tty.h>
#include <uapi/device.h>
#include <uapi/errno.h>
#include "internal.h"

/* /dev/tty is whatever terminal controls the caller. */
static int controlling_open(void *data, u32 flags, struct file **out)
{
    struct tty *tty = tty_of_session(current_task()->sid);
    int rc;

    (void)data;
    if (!tty)
        return -ENXIO;
    rc = tty_open_file(tty, flags, out);
    tty_put(tty);
    return rc;
}

static int console_open(void *data, u32 flags, struct file **out)
{
    (void)data;
    return tty_open_file(&console_tty, flags, out);
}

static int tty_devices_init(void)
{
    devfs_add(NULL, "tty", 0666, DEV_TTY, controlling_open, NULL);
    devfs_add(NULL, "console", 0600, DEV_CONSOLE, console_open, NULL);
    pty_init();
    return 0;
}

module_init(tty_devices_init);

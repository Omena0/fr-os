/*
 * screen.c - which process draws on the screen itself.
 */
#include <console.h>
#include <display.h>
#include <process.h>
#include <tty.h>
#include <uapi/errno.h>

/* The process that owns the screen, or 0. */
static u32 owner_pid;

int tty_screen_claim(void)
{
    struct task *t = current_task();

    if (!t || (owner_pid && owner_pid != t->pid))
        return -EPERM;
    owner_pid = t->pid;
    return 0;
}

void tty_screen_take_back(void)
{
    if (!owner_pid)
        return;
    owner_pid = 0;
    console_redraw();
}

void tty_screen_release(void)
{
    struct task *t = current_task();

    if (!t || owner_pid != t->pid)
        return;
    tty_screen_take_back();
    display_size_changed();     /* it may have, and waited for this */
}

bool tty_screen_owned(void)
{
    return owner_pid != 0;
}

u32 tty_screen_owner_pid(void)
{
    return owner_pid;
}

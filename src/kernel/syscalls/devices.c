/*
 * devices.c - the screen, keyboard, mouse and sound.
 */
#include <types.h>
#include <kstring.h>
#include <process.h>
#include <syscall.h>
#include <display.h>
#include <input.h>
#include <uapi/graphics.h>
#include <audio.h>
#include "syscalls.h"

long sc_screen_claim(struct syscall_regs *r)
{
    UNUSED(r);
    return tty_screen_claim();
}

long sc_screen_release(struct syscall_regs *r)
{
    UNUSED(r);
    tty_screen_release();
    return 0;
}

long sc_gfx_info(struct syscall_regs *r)
{
    struct gfx_display_info info = { .size = sizeof(info) };
    struct surface s;

    if (!display_get_surface(&s))
        return -ENODEV;
    info.width = s.width;
    info.height = s.height;
    info.pitch = s.pitch;
    info.bpp = s.bpp;
    info.red_shift = s.red_shift;
    info.green_shift = s.green_shift;
    info.blue_shift = s.blue_shift;
    return copy_to_user(arg0(r), &info, sizeof(info)) < 0 ? -EFAULT : 0;
}

/* gfx_present(pixels, size): show a picture that is as large as the screen. */
long sc_gfx_present(struct syscall_regs *r)
{
    u64 src = arg0(r), size = arg1(r), done = 0;
    struct surface s;
    u8 chunk[4096];

    if (!display_get_surface(&s) || s.bpp != 32)
        return -ENODEV;
    if (!tty_screen_owned() || tty_screen_owner_pid() != current_task()->pid)
        return -EPERM;
    if (size != (u64)s.width * s.height * 4 || !user_range_ok(syscall_user_mm(), src, size))
        return -EINVAL;
    while (done < size) {
        size_t n = (size_t)MIN(size - done, sizeof(chunk));
        int rc;

        if (copy_from_user(chunk, src + done, n) < 0)
            return -EFAULT;
        rc = display_write(done, chunk, n);
        if (rc < 0)
            return rc;
        done += n;
    }
    display_present();
    return 0;
}

/* --------------------------------------------------------------- input ----- */

/* kbd_state(mask): which keys below 64 are down. Games repeat them by themselves. */
long sc_kbd_state(struct syscall_regs *r)
{
    u64 mask = keyboard_state();

    return copy_to_user(arg0(r), &mask, sizeof(mask)) < 0 ? -EFAULT : 0;
}

/* kbd_typematic(value): how keys repeat. Returns what it was, and with a negative value
 * that is all. */
long sc_kbd_typematic(struct syscall_regs *r)
{
    long value = (long)arg0(r), previous = keyboard_repeat();

    if (value > 0x7F)
        return -EINVAL;
    if (value >= 0)
        keyboard_set_repeat((u8)value);
    return previous;
}

/* mouse_info(state): where the pointer is. Returns the size of the structure. */
long sc_mouse_info(struct syscall_regs *r)
{
    struct mouse_state state;

    pointer_get(&state);
    return copy_to_user(arg0(r), &state, sizeof(state)) < 0 ? -EFAULT : (long)sizeof(state);
}

/* --------------------------------------------------------------- audio ----- */

long sc_audio_write(struct syscall_regs *r)
{
    u64 buf = arg0(r);
    size_t count = (size_t)arg1(r);
    u8 samples[512];
    size_t done = 0;

    if (!user_range_ok(syscall_user_mm(), buf, count))
        return -EFAULT;
    /* Ends early when the ring is full. The program tries again later. */
    while (done < count) {
        size_t chunk = MIN(count - done, sizeof(samples));
        ssize_t taken;

        if (copy_from_user(samples, buf + done, chunk) < 0)
            return done ? (long)done : -EFAULT;
        taken = audio_write(samples, chunk);
        if (taken < 0)
            return done ? (long)done : taken;
        done += (size_t)taken;
        if ((size_t)taken < chunk)
            break;
    }
    return (long)done;
}

long sc_audio_stop(struct syscall_regs *r)
{
    audio_stop();
    return 0;
}

long sc_audio_set_format(struct syscall_regs *r)
{
    uint32_t rate = (uint32_t)arg0(r);

    if (rate < 4000u || rate > 48000u)
        return -EINVAL;
    audio_set_rate(rate);
    return 0;
}

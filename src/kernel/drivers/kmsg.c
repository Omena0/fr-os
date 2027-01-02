/*
 * kmsg.c - /dev/kmsg, the messages of the kernel for programs, as on Linux.
 *
 * Each read gives one message, and each open file starts with the oldest one:
 *
 *     PRIORITY,NUMBER,MICROSECONDS,-;TEXT
 *      SUBSYSTEM=NAME
 *      CPU=NUMBER
 *
 * The priority is that of syslog(3). Bytes in the text that are no characters are \xNN. What is
 * written is a message too, and can start with <PRIORITY>.
 */
#include <devfs.h>
#include <klog_buffer.h>
#include <kprintf.h>
#include <kstring.h>
#include <module.h>
#include <poll.h>
#include <process.h>
#include <vfs.h>
#include <uapi/device.h>
#include <uapi/errno.h>

static const u8 priorities[] = {
    [KLOG_DEBUG] = 7, [KLOG_INFO] = 6, [KLOG_WARN] = 4, [KLOG_ERROR] = 3, [KLOG_FATAL] = 2,
};

static size_t escape(char *to, const char *from)
{
    static const char digits[] = "0123456789abcdef";
    size_t n = 0;

    for (u8 c; (c = (u8)*from); from++) {
        if (c >= ' ' && c < 127 && c != '\\') {
            to[n++] = (char)c;
        } else {
            to[n++] = '\\';
            to[n++] = 'x';
            to[n++] = digits[c >> 4];
            to[n++] = digits[c & 15];
        }
    }
    return n;
}

static ssize_t read_message(struct file *f, void *buf, size_t count)
{
    struct klog_entry entry;
    char line[KLOG_TEXT_MAX * 4 + 128];
    size_t length;

    if (!klog_fetch(f->f_pos, &entry))
        return -EAGAIN;
    if (entry.number != f->f_pos && f->f_pos) {
        f->f_pos = entry.number;
        return -EPIPE;                  /* some are gone that were not read */
    }
    length = (size_t)ksnprintf(line, sizeof(line), "%u,%llu,%llu,-;",
                               priorities[entry.level], (unsigned long long)entry.number,
                               (unsigned long long)entry.time);
    length += escape(line + length, entry.text);
    length += (size_t)ksnprintf(line + length, sizeof(line) - length,
                                "\n SUBSYSTEM=%s\n CPU=%u\n", entry.subsystem, entry.cpu);
    if (length > count)
        return -EINVAL;
    memcpy(buf, line, length);
    f->f_pos = entry.number + 1;
    return (ssize_t)length;
}

static ssize_t kmsg_read(struct file *f, void *buf, size_t count)
{
    return file_wait_io(f, &klog_readers, read_message, buf, count);
}

static klog_level_t level_of(unsigned priority)
{
    return priority <= 2 ? KLOG_FATAL : priority == 3 ? KLOG_ERROR : priority == 4 ? KLOG_WARN
         : priority <= 6 ? KLOG_INFO : KLOG_DEBUG;
}

static ssize_t kmsg_write(struct file *f, const void *buf, size_t count)
{
    klog_level_t level = KLOG_INFO;
    const char *text = buf;
    size_t start = 0;

    (void)f;
    if (count >= KLOG_TEXT_MAX)
        return -EINVAL;
    if (count >= 3 && text[0] == '<' && text[1] >= '0' && text[1] <= '7' && text[2] == '>') {
        level = level_of((unsigned)(text[1] - '0'));
        start = 3;
    }
    klog_emit(level, "user", "%.*s", (int)(count - start), text + start);
    return (ssize_t)count;
}

static u32 kmsg_poll(struct file *f, struct poll_table *table)
{
    poll_wait(table, &klog_readers);
    return POLL_WRITABLE | (f->f_pos < klog_next_number() ? POLL_READABLE : 0);
}

/* To the oldest message, or behind the newest. There are no other places. */
static s64 kmsg_seek(struct file *f, s64 offset, u32 whence)
{
    if (offset || whence == 1)
        return -EINVAL;
    f->f_pos = whence == 2 ? klog_next_number() : 0;
    return 0;
}

static int kmsg_stat(struct file *f, struct kstat *st)
{
    (void)f;
    memset(st, 0, sizeof(*st));
    st->mode = VFS_IFCHR | 0600;
    st->nlink = 1;
    st->blksize = PAGE_SIZE;
    st->rdev = DEV_KMSG;
    return 0;
}

static const struct file_ops kmsg_ops = {
    .read = kmsg_read, .write = kmsg_write, .poll = kmsg_poll, .seek = kmsg_seek,
    .stat = kmsg_stat,
};

static int kmsg_open(void *data, u32 flags, struct file **out)
{
    *out = file_alloc(&kmsg_ops, data, flags);
    return *out ? 0 : -ENOMEM;
}

/* Only for root: the messages have addresses of the kernel in them. */
static int kmsg_init(void)
{
    return devfs_add(NULL, "kmsg", 0600, DEV_KMSG, kmsg_open, NULL) ? 0 : -ENOMEM;
}

module_init(kmsg_init);

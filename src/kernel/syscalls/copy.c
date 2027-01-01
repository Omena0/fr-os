/*
 * copy.c - copying between files without going through the program:
 * copy_file_range(2) and sendfile(2).
 */
#include <types.h>
#include <process.h>
#include <signals.h>
#include <vfs.h>
#include <syscall.h>
#include <uapi/errno.h>
#include "syscalls.h"

/* A file and where in it to read or write: at `pos`, or at the file's own position
 * if `own` is set. */
struct copy_end {
    struct file *f;
    u64 pos;
    bool own;
};

/* Do one read or write at an end of the copy, and move on by the result. */
static ssize_t transfer(struct copy_end *end, void *buf, size_t count, bool write)
{
    struct file *f = end->f;
    bool seekable = file_seekable(f);
    u64 saved = 0;
    ssize_t n;

    if (seekable) {
        spinlock_acquire(&f->pos_lock);
        saved = f->f_pos;
        if (!end->own)
            f->f_pos = end->pos;
    }
    n = write ? f->ops->write(f, buf, count) : f->ops->read(f, buf, count);
    if (seekable) {
        if (!end->own)
            f->f_pos = saved;
        spinlock_release(&f->pos_lock);
    }
    if (n > 0)
        end->pos += (u64)n;
    return n;
}

/* Take back what was read and could not be written. */
static void unread(struct copy_end *end, size_t count)
{
    struct file *f = end->f;

    end->pos -= count;
    if (!end->own || !count)
        return;
    spinlock_acquire(&f->pos_lock);
    f->f_pos -= count;
    spinlock_release(&f->pos_lock);
}

static long copy(struct copy_end *in, struct copy_end *out, size_t count)
{
    u8 buf[IO_CHUNK];
    size_t done = 0;
    long rc = 0;

    while (done < count) {
        ssize_t got = transfer(in, buf, MIN(count - done, sizeof(buf)), false);
        ssize_t put = 0;

        if (got <= 0) {
            rc = got;
            break;
        }
        while (put < got) {
            ssize_t n = transfer(out, buf + put, (size_t)(got - put), true);

            if (n <= 0) {
                rc = n;
                break;
            }
            put += n;
        }
        done += (size_t)put;
        if (put < got) {
            unread(in, (size_t)(got - put));
            break;
        }
        if (signal_interrupted()) {
            rc = -ERESTARTSYS;
            break;
        }
    }
    return done ? (long)done : rc;
}

/* Fill in an end from a descriptor and an optional pointer to an offset. */
static long end_open(struct copy_end *end, int fd, u64 uoffset, bool write)
{
    u32 refused = write ? O_RDONLY : O_WRONLY;
    s64 offset = 0;

    end->own = uoffset == 0;
    if (uoffset && copy_from_user(&offset, uoffset, sizeof(offset)) < 0)
        return -EFAULT;
    if (offset < 0)
        return -EINVAL;
    end->pos = (u64)offset;
    end->f = fd_get(caller(), fd);
    if (!end->f)
        return -EBADF;
    if ((end->f->f_flags & O_ACCMODE) == refused ||
        !(write ? (void *)end->f->ops->write : (void *)end->f->ops->read))
        return -EBADF;
    return 0;
}

/* Close it, and tell the program how far it went. */
static long end_close(struct copy_end *end, u64 uoffset, long rc)
{
    s64 offset = (s64)end->pos;

    file_put(end->f);
    if (rc >= 0 && uoffset && copy_to_user(uoffset, &offset, sizeof(offset)) < 0)
        return -EFAULT;
    return rc;
}

static bool is_regular(const struct file *f)
{
    return vfs_file_is_fs(f) &&
           (vfs_file_inode(f)->mode & VFS_IFMT) == VFS_IFREG;
}

/* Whether the copy would read what it has written. */
static bool overlaps(const struct copy_end *in, const struct copy_end *out,
                     size_t count)
{
    u64 from = in->own ? in->f->f_pos : in->pos;
    u64 to = out->own ? out->f->f_pos : out->pos;

    return vfs_file_inode(in->f) && vfs_file_inode(in->f) == vfs_file_inode(out->f) &&
           from < to + count && to < from + count;
}

/* The most that one call copies, so that the positions cannot overflow. */
#define COPY_MAX 0x7ffff000UL

long sc_copy_file_range(struct syscall_regs *r)
{
    u64 uin = arg1(r), uout = arg3(r);
    size_t count = MIN((size_t)arg4(r), (size_t)COPY_MAX);
    struct copy_end in = { 0 }, out = { 0 };
    long rc;

    if (arg5(r))
        return -EINVAL;
    rc = end_open(&in, (int)(s32)arg0(r), uin, false);
    if (rc == 0)
        rc = end_open(&out, (int)(s32)arg2(r), uout, true);
    if (rc == 0 && (!is_regular(in.f) || !is_regular(out.f)))
        rc = -EINVAL;
    if (rc == 0 && (out.f->f_flags & O_APPEND))
        rc = -EBADF;
    if (rc == 0 && overlaps(&in, &out, count))
        rc = -EINVAL;
    if (rc == 0)
        rc = copy(&in, &out, count);
    rc = end_close(&in, uin, rc);
    return end_close(&out, uout, rc);
}

long sc_sendfile(struct syscall_regs *r)
{
    u64 uin = arg2(r);
    size_t count = MIN((size_t)arg3(r), (size_t)COPY_MAX);
    struct copy_end in = { 0 }, out = { 0 };
    long rc = end_open(&in, (int)(s32)arg1(r), uin, false);

    if (rc == 0)
        rc = end_open(&out, (int)(s32)arg0(r), 0, true);
    /* What is read has to stay available until it is written. */
    if (rc == 0 && !is_regular(in.f))
        rc = -EINVAL;
    if (rc == 0)
        rc = copy(&in, &out, count);
    rc = end_close(&in, uin, rc);
    file_put(out.f);
    return rc;
}

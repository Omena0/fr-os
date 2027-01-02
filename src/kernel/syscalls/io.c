/*
 * io.c - reading and writing open files.
 */
#include <types.h>
#include <process.h>
#include <vfs.h>
#include <syscall.h>
#include "syscalls.h"

/*
 * Common bounce-buffer IO loop for file_read and file_write. The buffer is on the
 * kernel stack rather than a per-CPU static: a single shared object would tear data
 * between two CPUs servicing a read and a write at the same time, and a per-CPU array
 * of 256 pages would not fit in the kernel image budget.
 *
 * The two paths are mirror images -- read copies file->bounce->user,
 * write copies user->bounce->file -- and shared the same loop,
 * bounds checks and short-count handling. is_write selects the
 * direction; the per-op validation (mode bits, f_ops presence) is
 * the caller's responsibility.
 *
 * A read from anything but a regular file ends after one chunk. Asking such a
 * file again could block, or fail and lose the bytes it already gave. A write
 * that fails part of the way reports what it wrote.
 *
 * Returns the number of bytes transferred, or a negative errno.
 */
static long file_io(struct task *t, struct file *f, u64 buf,
            size_t count, bool is_write)
{
    ssize_t total = 0;
    u8 bounce[IO_CHUNK];

    (void)t;
    while (count) {
        size_t chunk = count > IO_CHUNK ? IO_CHUNK : count;
        long rc;
        ssize_t n;

        if (is_write) {
            rc = copy_from_user(bounce, buf + (u64)total, chunk);
            if (rc < 0)
                return rc;
            n = f->ops->write(f, bounce, chunk);
            if (n < 0)
                return total ? total : (long)n;
        } else {
            n = f->ops->read(f, bounce, chunk);
            if (n < 0)
                return (long)n;
            /* Read into the bounce buffer first and only
             * then into the user page, so a short tty read
             * cannot leave a partial, unvalidated copy behind.
             */
            rc = copy_to_user(buf + (u64)total, bounce,
                      (size_t)n);
            if (rc < 0)
                return rc;
        }

        if (n == 0)
            break;
        total += n;
        count -= (size_t)n;
        if ((size_t)n < chunk || (!is_write && !file_seekable(f)))
            break;
    }
    return total;
}

long file_may_transfer(const struct file *f, bool write)
{
    u32 mode = __atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_ACCMODE;

    if (mode == (write ? O_RDONLY : O_WRONLY))
        return -EBADF;
    /* It is open, and nothing that can be read or written, such as an epoll instance. */
    if (!f->ops || !(write ? (void *)f->ops->write : (void *)f->ops->read))
        return -EINVAL;
    return 0;
}

static long file_read(struct task *t, int fd, u64 buf, size_t count)
{
    struct file *f = fd_get(t, fd);
    long rc;

    if (!f)
        return -EBADF;
    rc = file_may_transfer(f, false);
    if (rc < 0 || count == 0) {
        file_put(f);
        return rc;
    }
    if (user_write_range_prepare(t->mm, buf, count) < 0)
        rc = -EFAULT;
    else if (file_seekable(f)) {
        spinlock_acquire(&f->pos_lock);
        rc = file_io(t, f, buf, count, false);
        spinlock_release(&f->pos_lock);
    } else {
        rc = file_io(t, f, buf, count, false);
    }

    file_put(f);
    return rc;
}

static long file_write(struct task *t, int fd, u64 buf, size_t count)
{
    struct file *f = fd_get(t, fd);
    long rc;

    if (!f)
        return -EBADF;
    rc = file_may_transfer(f, true);
    if (rc < 0 || count == 0) {
        file_put(f);
        return rc;
    }
    if (!user_range_ok(t->mm, buf, count))
        rc = -EFAULT;
    else if (file_seekable(f)) {
        spinlock_acquire(&f->pos_lock);
        rc = file_io(t, f, buf, count, true);
        spinlock_release(&f->pos_lock);
    } else {
        rc = file_io(t, f, buf, count, true);
    }

    file_put(f);
    return rc;
}

long sc_read(struct syscall_regs *r)
{
    return file_read(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r));
}

long sc_write(struct syscall_regs *r)
{
    return file_write(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r));
}

/* readv(2)/writev(2) and preadv(2)/pwritev(2): gather/scatter through the same
 * buffered file_io, one iovec at a time. When `base_off` is >= 0 the transfer
 * uses that fixed file offset (preadv/pwritev, POSIX-contiguous across
 * segments) and the descriptor's f_pos is borrowed under one pos_lock
 * acquisition; otherwise each segment uses the descriptor's position like a
 * plain read/write (readv/writev). A short read stops without touching the
 * rest. */
static long do_readv_at(struct task *t, int fd, u64 uvec, size_t iovcnt,
                        bool is_write, long base_off)
{
    struct file *f;
    u64 total = 0;

    if (iovcnt == 0)
        return 0;
    if (iovcnt > IOV_MAX)
        return -EINVAL;

    if (base_off < 0) {
        for (size_t i = 0; i < iovcnt; i++) {
            struct iovec seg;
            long n;

            if (copy_from_user(&seg, uvec + (u64)i * sizeof(seg),
                               sizeof(seg)) < 0)
                return -EFAULT;
            if (is_write) {
                if (!user_range_ok(t->mm, (u64)seg.iov_base, seg.iov_len))
                    return -EFAULT;
                n = file_write(t, fd, (u64)seg.iov_base, seg.iov_len);
            } else {
                if (user_write_range_prepare(t->mm, (u64)seg.iov_base,
                                             seg.iov_len) < 0)
                    return -EFAULT;
                n = file_read(t, fd, (u64)seg.iov_base, seg.iov_len);
            }
            if (n < 0)
                return total ? (long)total : n;
            total += (u64)n;
            if ((size_t)n < seg.iov_len)
                break;   /* short read: POSIX stops for readv */
        }
        return (long)total;
    }

    /* Fixed offset: hold the file across all segments under one lock. */
    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    if (!file_seekable(f)) {
        file_put(f);
        return -ESPIPE;
    }
    spinlock_acquire(&f->pos_lock);
    u64 saved = f->f_pos;

    f->f_pos = (u64)base_off;
    for (size_t i = 0; i < iovcnt; i++) {
        struct iovec seg;
        long n;

        if (copy_from_user(&seg, uvec + (u64)i * sizeof(seg), sizeof(seg)) < 0) {
            f->f_pos = saved;
            spinlock_release(&f->pos_lock);
            file_put(f);
            return total ? (long)total : -EFAULT;
        }
        if (is_write) {
            if (!user_range_ok(t->mm, (u64)seg.iov_base, seg.iov_len)) {
                f->f_pos = saved;
                spinlock_release(&f->pos_lock);
                file_put(f);
                return total ? (long)total : -EFAULT;
            }
            n = file_io(t, f, (u64)seg.iov_base, seg.iov_len, true);
        } else {
            if (user_write_range_prepare(t->mm, (u64)seg.iov_base,
                                         seg.iov_len) < 0) {
                f->f_pos = saved;
                spinlock_release(&f->pos_lock);
                file_put(f);
                return total ? (long)total : -EFAULT;
            }
            n = file_io(t, f, (u64)seg.iov_base, seg.iov_len, false);
        }
        if (n < 0) {
            f->f_pos = saved;
            spinlock_release(&f->pos_lock);
            file_put(f);
            return total ? (long)total : n;
        }
        total += (u64)n;
        if ((size_t)n < seg.iov_len)
            break;
    }
    f->f_pos = saved;
    spinlock_release(&f->pos_lock);
    file_put(f);
    return (long)total;
}

static long do_readv(struct task *t, int fd, u64 uvec, size_t iovcnt,
                     bool is_write)
{
    return do_readv_at(t, fd, uvec, iovcnt, is_write, -1);
}

long sc_readv(struct syscall_regs *r)
{
    return do_readv(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r),
                    false);
}

long sc_writev(struct syscall_regs *r)
{
    return do_readv(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r),
                    true);
}

long sc_preadv(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 uvec = arg1(r);
    size_t iovcnt = (size_t)arg2(r);
    long off = (long)arg3(r);

    if (off < 0)
        return -EINVAL;
    return do_readv_at(t, fd, uvec, iovcnt, false, off);
}

long sc_pwritev(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 uvec = arg1(r);
    size_t iovcnt = (size_t)arg2(r);
    long off = (long)arg3(r);

    if (off < 0)
        return -EINVAL;
    return do_readv_at(t, fd, uvec, iovcnt, true, off);
}

/* pread(2)/pwrite(2): I/O at an explicit offset without disturbing the
 * descriptor's file position. We save f_pos under the same lock as read and
 * write, do the transfer, and restore it, so a concurrent read/write/lseek
 * still serialises on pos_lock. */
static long do_pos_io(struct task *t, struct file *f, u64 buf,
                      size_t count, u64 offset, bool is_write)
{
    u64 saved;
    long rc;

    spinlock_acquire(&f->pos_lock);
    saved = f->f_pos;
    f->f_pos = offset;
    rc = file_io(t, f, buf, count, is_write);
    f->f_pos = saved;
    spinlock_release(&f->pos_lock);
    return rc;
}

long sc_pread(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 buf = arg1(r);
    size_t count = (size_t)arg2(r);
    u64 offset = arg3(r);
    struct file *f;
    long rc;

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    rc = file_may_transfer(f, false);
    if (rc < 0) {
        file_put(f);
        return rc;
    }
    if (offset > (u64)SIZE_MAX / 2)
        rc = -EINVAL;
    else if (!file_seekable(f))
        rc = -ESPIPE;
    else if (count == 0)
        rc = 0;
    else if (user_write_range_prepare(t->mm, buf, count) < 0)
        rc = -EFAULT;
    else
        rc = do_pos_io(t, f, buf, count, offset, false);
    file_put(f);
    return rc;
}

long sc_pwrite(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 buf = arg1(r);
    size_t count = (size_t)arg2(r);
    u64 offset = arg3(r);
    struct file *f;
    long rc;

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    rc = file_may_transfer(f, true);
    if (rc < 0) {
        file_put(f);
        return rc;
    }
    if (offset > (u64)SIZE_MAX / 2)
        rc = -EINVAL;
    else if (!file_seekable(f))
        rc = -ESPIPE;
    else if (count == 0)
        rc = 0;
    else if (!user_range_ok(t->mm, buf, count))
        rc = -EFAULT;
    else
        rc = do_pos_io(t, f, buf, count, offset, true);
    file_put(f);
    return rc;
}

long sc_lseek(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    s64 offset = (s64)arg1(r);
    u64 base, target;
    u32 whence = (u32)arg2(r);
    long rc;

    if (!f)
        return -EBADF;
    if (whence > 2) {
        rc = -EINVAL;
        goto out;
    }
    if (!file_seekable(f)) {
        rc = f->ops && f->ops->seek ? f->ops->seek(f, offset, whence) : -ESPIPE;
        goto out;
    }

    spinlock_acquire(&f->pos_lock);
    if (whence == 0)
        base = 0;
    else if (whence == 1)
        base = f->f_pos;
    else
        base = f->ops->size(f);

    if (offset < 0) {
        u64 magnitude = (u64)(-(offset + 1)) + 1;
        if (magnitude > base) {
            spinlock_release(&f->pos_lock);
            rc = -EINVAL;
            goto out;
        }
        target = base - magnitude;
    } else {
        if ((u64)offset > 0x7fffffffffffffffULL - base) {
            spinlock_release(&f->pos_lock);
            rc = -EOVERFLOW;
            goto out;
        }
        target = base + (u64)offset;
    }

    f->f_pos = target;
    spinlock_release(&f->pos_lock);
    rc = (long)target;
out:
    file_put(f);
    return rc;
}

long sc_getdents(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    u64 user = arg1(r);
    size_t count = (size_t)arg2(r);
    u8 buf[512];
    long total = 0;

    if (!f)
        return -EBADF;
    if (!f->ops || !f->ops->readdir) {
        file_put(f);
        return -ENOTDIR;
    }

    spinlock_acquire(&f->pos_lock);
    while ((size_t)total < count) {
        struct kdirent *de = (struct kdirent *)buf;
        u64 saved = f->f_pos;
        int ret = f->ops->readdir(f, de, sizeof(buf));

        if (ret < 0) {
            f->f_pos = saved;
            total = total ? total : ret;
            break;
        }
        if (ret == 0)
            break;
        if (de->d_reclen == 0 || de->d_reclen > sizeof(buf)) {
            total = total ? total : -EIO;
            break;
        }
        if ((size_t)total + de->d_reclen > count) {
            f->f_pos = saved;
            break;
        }
        if (copy_to_user(user + (u64)total, buf, de->d_reclen) < 0) {
            f->f_pos = saved;
            total = total ? total : -EFAULT;
            break;
        }
        total += de->d_reclen;
    }

    spinlock_release(&f->pos_lock);
    file_put(f);
    return total;
}

/* fsync(2) and fdatasync(2), which are the same. */
long sc_fsync(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    long rc;

    if (!f)
        return -EBADF;
    rc = f->ops->fsync ? f->ops->fsync(f) : -EINVAL;
    file_put(f);
    return rc;
}

long sc_sync(struct syscall_regs *r)
{
    (void)r;
    vfs_sync();
    return 0;
}

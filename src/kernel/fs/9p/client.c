/*
 * client.c - the messages of 9P2000.L. See client.h.
 *
 * Every message begins with its length, its type and a tag. The answer to a request
 * has the next type, or is an error. All numbers are little-endian and not aligned.
 */
#include <klog.h>
#include <kstring.h>
#include <ktime.h>
#include <uapi/device.h>
#include <uapi/errno.h>
#include <vmm.h>
#include <uapi/mount.h>
#include "client.h"

KLOG_SUBSYSTEM("9p");

#define VERSION "9P2000.L"

enum p9_type {
    RLERROR      = 7,
    TSTATFS      = 8,
    TLOPEN       = 12,
    TLCREATE     = 14,
    TSYMLINK     = 16,
    TMKNOD       = 18,
    TREADLINK    = 22,
    TGETATTR     = 24,
    TSETATTR     = 26,
    TREADDIR     = 40,
    TFSYNC       = 50,
    TLINK        = 70,
    TMKDIR       = 72,
    TRENAMEAT    = 74,
    TUNLINKAT    = 76,
    TVERSION     = 100,
    TATTACH      = 104,
    TWALK        = 110,
    TREAD        = 116,
    TWRITE       = 118,
    TCLUNK       = 120,
};

#define HEADER_BYTES    7u              /* length, type and tag */
#define TAG             0u
#define NO_TAG          0xFFFFu         /* for TVERSION */
#define NO_UID          (~0u)
#define SERVER_ERRNO_MAX 4095u

/* More than what stands before the data in TWRITE, RREAD and RREADDIR. */
#define DATA_OVERHEAD   24u
#define SIZE_MIN        4096u

#define GETATTR_BASIC   0x7FFull        /* everything that stat has */
#define REMOVE_DIR      0x200u

/* --------------------------------------------------------------- messages -- */

static void *message_take(struct p9_client *c, size_t n)
{
    void *p = c->message + c->at;

    if (c->broken || n > c->end - c->at) {
        c->broken = true;
        return NULL;
    }
    c->at += (u32)n;
    return p;
}

static void put(struct p9_client *c, const void *value, size_t n)
{
    void *p = message_take(c, n);

    if (p)
        memcpy(p, value, n);
}

static void put8(struct p9_client *c, u8 x)   { put(c, &x, sizeof(x)); }
static void put16(struct p9_client *c, u16 x) { put(c, &x, sizeof(x)); }
static void put32(struct p9_client *c, u32 x) { put(c, &x, sizeof(x)); }
static void put64(struct p9_client *c, u64 x) { put(c, &x, sizeof(x)); }

static void put_string(struct p9_client *c, const char *s)
{
    size_t n = strlen(s);

    if (n > 0xFFFF)
        c->broken = true;
    put16(c, (u16)n);
    put(c, s, n);
}

static void get(struct p9_client *c, void *value, size_t n)
{
    const void *p = message_take(c, n);

    if (p)
        memcpy(value, p, n);
    else
        memset(value, 0, n);
}

static u8 get8(struct p9_client *c)   { u8 x;  get(c, &x, sizeof(x)); return x; }
static u16 get16(struct p9_client *c) { u16 x; get(c, &x, sizeof(x)); return x; }
static u32 get32(struct p9_client *c) { u32 x; get(c, &x, sizeof(x)); return x; }
static u64 get64(struct p9_client *c) { u64 x; get(c, &x, sizeof(x)); return x; }

static u64 get_time(struct p9_client *c)
{
    s64 seconds = (s64)get64(c);
    u64 ns = get64(c);

    return seconds < 0 ? 0 : (u64)seconds * NSEC_PER_SEC + ns;
}

static void get_qid(struct p9_client *c, struct p9_qid *qid)
{
    qid->type = get8(c);
    qid->version = get32(c);
    qid->path = get64(c);
}

static void begin(struct p9_client *c, enum p9_type type)
{
    c->message = c->channel->request;
    c->at = 0;
    c->end = c->size;
    c->broken = false;
    put32(c, 0);                        /* call() knows the length */
    put8(c, (u8)type);
    put16(c, type == TVERSION ? NO_TAG : TAG);
}

/* Send the request. After 0 the rest of the answer can be read. */
static int call(struct p9_client *c)
{
    u8 type = c->message[4];
    u16 tag;
    u32 length = c->at, answer;
    int rc;

    if (c->broken)
        return -ENAMETOOLONG;           /* only strings can be too long */
    memcpy(c->message, &length, sizeof(length));
    memcpy(&tag, c->message + 5, sizeof(tag));
    rc = c->channel->exchange(c->channel, length);
    if (rc < 0)
        return rc;

    c->message = c->channel->reply;
    c->at = 0;
    c->end = (u32)rc;
    length = get32(c);
    answer = get8(c);
    if (c->broken || length < HEADER_BYTES || length > c->end || get16(c) != tag) {
        klog(KLOG_ERROR, "%s: bad answer to request %u", c->channel->tag, type);
        return -EIO;
    }
    c->end = length;
    if (answer == RLERROR) {
        u32 error = get32(c);

        return c->broken || !error || error > SERVER_ERRNO_MAX ? -EIO : -(int)error;
    }
    return answer == type + 1u ? 0 : -EIO;
}

/* The end of a call whose answer has been read. */
static int finish(const struct p9_client *c)
{
    return c->broken ? -EIO : 0;
}

/* ------------------------------------------------------------------- fids -- */

static u32 fid_new(struct p9_client *c)
{
    return c->free_count ? c->free_fids[--c->free_count] : c->next_fid++;
}

static void fid_free(struct p9_client *c, u32 fid)
{
    if (c->free_count == c->free_room) {
        u32 room = c->free_room ? c->free_room * 2 : 64;
        u32 *fids = kmalloc(room * sizeof(*fids));

        if (!fids)
            return;                     /* that number is not used again */
        memcpy(fids, c->free_fids, c->free_count * sizeof(*fids));
        kfree(c->free_fids, c->free_room * sizeof(*fids));
        c->free_fids = fids;
        c->free_room = room;
    }
    c->free_fids[c->free_count++] = fid;
}

int p9_walk(struct p9_client *c, u32 fid, const char *name, u32 *out,
            struct p9_qid *qid)
{
    u32 new = fid_new(c);
    u16 found;
    int rc;

    begin(c, TWALK);
    put32(c, fid);
    put32(c, new);
    put16(c, name ? 1 : 0);
    if (name)
        put_string(c, name);
    rc = call(c);
    if (rc == 0) {
        found = get16(c);
        if (found != (name ? 1 : 0))
            rc = -ENOENT;
        else if (name && qid)
            get_qid(c, qid);
        if (rc == 0)
            rc = finish(c);
    }
    if (rc < 0) {
        fid_free(c, new);
        return rc;
    }
    *out = new;
    return 0;
}

/* The server forgets the fid even if it reports an error. */
void p9_clunk(struct p9_client *c, u32 fid)
{
    if (fid == P9_NO_FID)
        return;
    begin(c, TCLUNK);
    put32(c, fid);
    call(c);
    fid_free(c, fid);
}

/* ------------------------------------------------------------- connection -- */

int p9_connect(struct p9_client *c, struct p9_channel *ch, u32 *root,
               struct p9_qid *qid)
{
    char version[sizeof(VERSION)] = "";
    u16 length;
    int rc;

    *c = (struct p9_client){ .channel = ch, .size = ch->size };
    begin(c, TVERSION);
    put32(c, ch->size);
    put_string(c, VERSION);
    rc = call(c);
    if (rc < 0)
        return rc;
    c->size = MIN(get32(c), ch->size);
    length = get16(c);
    if (length == strlen(VERSION))
        get(c, version, length);
    if (finish(c) < 0 || c->size < SIZE_MIN || strcmp(version, VERSION)) {
        klog(KLOG_ERROR, "%s: the server does not speak %s", ch->tag, VERSION);
        return -EPROTONOSUPPORT;
    }

    *root = fid_new(c);
    begin(c, TATTACH);
    put32(c, *root);
    put32(c, P9_NO_FID);                /* no authentication */
    put_string(c, "root");
    put_string(c, "");
    put32(c, NO_UID);
    rc = call(c);
    if (rc < 0)
        return rc;
    get_qid(c, qid);
    return finish(c);
}

void p9_disconnect(struct p9_client *c)
{
    kfree(c->free_fids, c->free_room * sizeof(*c->free_fids));
    c->free_fids = NULL;
    c->free_count = c->free_room = 0;
}

/* ------------------------------------------------------------- attributes -- */

int p9_statfs(struct p9_client *c, u32 fid, struct statfs *out)
{
    int rc;

    begin(c, TSTATFS);
    put32(c, fid);
    rc = call(c);
    if (rc < 0)
        return rc;
    get32(c);                           /* the type there */
    out->f_bsize = out->f_frsize = get32(c);
    out->f_blocks = get64(c);
    out->f_bfree = get64(c);
    out->f_bavail = get64(c);
    out->f_files = get64(c);
    out->f_ffree = get64(c);
    get64(c);                           /* the number there */
    out->f_namelen = get32(c);
    return c->broken ? -EIO : 0;
}

int p9_getattr(struct p9_client *c, u32 fid, struct p9_attr *attr)
{
    struct p9_qid qid;
    int rc;

    begin(c, TGETATTR);
    put32(c, fid);
    put64(c, GETATTR_BASIC);
    rc = call(c);
    if (rc < 0)
        return rc;
    get64(c);                           /* which fields are valid */
    get_qid(c, &qid);
    attr->mode = get32(c);
    attr->uid = get32(c);
    attr->gid = get32(c);
    attr->nlink = get64(c);
    attr->rdev = get64(c);
    attr->size = get64(c);
    get64(c);                           /* the size of a block */
    attr->blocks = get64(c);
    attr->atime = get_time(c);
    attr->mtime = get_time(c);
    attr->ctime = get_time(c);
    return finish(c);
}

int p9_setattr(struct p9_client *c, u32 fid, u32 which, const struct p9_attr *attr)
{
    begin(c, TSETATTR);
    put32(c, fid);
    put32(c, which);
    put32(c, attr->mode);
    put32(c, attr->uid);
    put32(c, attr->gid);
    put64(c, attr->size);
    put64(c, attr->atime / NSEC_PER_SEC);
    put64(c, attr->atime % NSEC_PER_SEC);
    put64(c, attr->mtime / NSEC_PER_SEC);
    put64(c, attr->mtime % NSEC_PER_SEC);
    return call(c);
}

/* --------------------------------------------------------- reading, writing -- */

int p9_open(struct p9_client *c, u32 fid, u32 flags)
{
    begin(c, TLOPEN);
    put32(c, fid);
    put32(c, flags);
    return call(c);
}

int p9_create(struct p9_client *c, u32 fid, const char *name, u32 flags, u32 mode)
{
    begin(c, TLCREATE);
    put32(c, fid);
    put_string(c, name);
    put32(c, flags);
    put32(c, mode);
    put32(c, 0);                        /* the group */
    return call(c);
}

/* TREAD and TREADDIR look the same. */
static ssize_t read_data(struct p9_client *c, enum p9_type type, u32 fid, u64 off,
                         void *buf, size_t len)
{
    u32 n = (u32)MIN(len, (size_t)(c->size - DATA_OVERHEAD));
    int rc;

    begin(c, type);
    put32(c, fid);
    put64(c, off);
    put32(c, n);
    rc = call(c);
    if (rc < 0)
        return rc;
    len = get32(c);
    if (len > n)
        return -EIO;
    get(c, buf, len);
    rc = finish(c);
    return rc < 0 ? rc : (ssize_t)len;
}

ssize_t p9_read(struct p9_client *c, u32 fid, u64 off, void *buf, size_t len)
{
    return read_data(c, TREAD, fid, off, buf, len);
}

ssize_t p9_readdir(struct p9_client *c, u32 fid, u64 off, void *buf, size_t len)
{
    return read_data(c, TREADDIR, fid, off, buf, len);
}

ssize_t p9_write(struct p9_client *c, u32 fid, u64 off, const void *buf, size_t len)
{
    u32 n = (u32)MIN(len, (size_t)(c->size - DATA_OVERHEAD)), written;
    int rc;

    begin(c, TWRITE);
    put32(c, fid);
    put64(c, off);
    put32(c, n);
    put(c, buf, n);
    rc = call(c);
    if (rc < 0)
        return rc;
    written = get32(c);
    rc = finish(c);
    return rc < 0 ? rc : written > n ? -EIO : (ssize_t)written;
}

ssize_t p9_readlink(struct p9_client *c, u32 fid, char *buf, size_t len)
{
    int rc;

    begin(c, TREADLINK);
    put32(c, fid);
    rc = call(c);
    if (rc < 0)
        return rc;
    len = MIN(len, (size_t)get16(c));
    get(c, buf, len);
    rc = finish(c);
    return rc < 0 ? rc : (ssize_t)len;
}

bool p9_next_dirent(const void *buf, size_t len, size_t *at, struct p9_dirent *out)
{
    /* Only the functions that read a message are used here. */
    struct p9_client c = { .message = (u8 *)buf, .at = (u32)*at, .end = (u32)len };

    get_qid(&c, &out->qid);
    out->next = get64(&c);
    out->type = get8(&c);
    out->length = get16(&c);
    out->name = message_take(&c, out->length);
    *at = c.at;
    return !c.broken;
}

/* ------------------------------------------------------------------ names -- */

int p9_mkdir(struct p9_client *c, u32 dir, const char *name, u32 mode)
{
    begin(c, TMKDIR);
    put32(c, dir);
    put_string(c, name);
    put32(c, mode);
    put32(c, 0);                        /* the group */
    return call(c);
}

int p9_mknod(struct p9_client *c, u32 dir, const char *name, u32 mode, u32 rdev)
{
    begin(c, TMKNOD);
    put32(c, dir);
    put_string(c, name);
    put32(c, mode);
    put32(c, DEV_MAJOR(rdev));
    put32(c, DEV_MINOR(rdev));
    put32(c, 0);                        /* the group */
    return call(c);
}

int p9_symlink(struct p9_client *c, u32 dir, const char *name, const char *target)
{
    begin(c, TSYMLINK);
    put32(c, dir);
    put_string(c, name);
    put_string(c, target);
    put32(c, 0);                        /* the group */
    return call(c);
}

int p9_link(struct p9_client *c, u32 dir, const char *name, u32 fid)
{
    begin(c, TLINK);
    put32(c, dir);
    put32(c, fid);
    put_string(c, name);
    return call(c);
}

int p9_rename(struct p9_client *c, u32 odir, const char *oname, u32 ndir,
              const char *nname)
{
    begin(c, TRENAMEAT);
    put32(c, odir);
    put_string(c, oname);
    put32(c, ndir);
    put_string(c, nname);
    return call(c);
}

int p9_unlink(struct p9_client *c, u32 dir, const char *name, bool is_dir)
{
    begin(c, TUNLINKAT);
    put32(c, dir);
    put_string(c, name);
    put32(c, is_dir ? REMOVE_DIR : 0);
    return call(c);
}

int p9_fsync(struct p9_client *c, u32 fid)
{
    begin(c, TFSYNC);
    put32(c, fid);
    put32(c, 0);                        /* the attributes as well */
    return call(c);
}

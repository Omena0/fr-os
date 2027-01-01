/*
 * test_beta.c - a module that needs another one, and keeps itself in use while its file is
 * open.
 */
#include <devfs.h>
#include <module.h>
#include <process.h>
#include <uapi/device.h>
#include <uapi/errno.h>

MODULE_DEPENDS("test_alpha");

extern int test_alpha_count(void);

static struct devfs_node *node;

static ssize_t beta_read(struct file *f, void *buf, size_t count)
{
    (void)f;
    if (!count)
        return 0;
    *(char *)buf = (char)('0' + test_alpha_count());
    return 1;
}

static const struct file_ops beta_ops = { .owner = THIS_MODULE, .read = beta_read };

static int beta_open(void *data, u32 flags, struct file **out)
{
    *out = file_alloc(&beta_ops, data, flags);
    return *out ? 0 : -ENOMEM;
}

static int beta_init(void)
{
    node = devfs_add(NULL, "test_beta", 0666, DEV_MAKE(240, 0), beta_open, NULL);
    return node ? 0 : -ENOMEM;
}

static void beta_exit(void)
{
    devfs_remove(node);
}

module_init(beta_init);
module_exit(beta_exit);

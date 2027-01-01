/*
 * initcall.c - starting the built-in drivers and filesystems.
 */
#include <klog.h>
#include <module.h>
#include <types.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("init");

/* From link.ld. */
extern const struct initcall _initcalls[], _einitcalls[];

void initcalls_run(void)
{
    for (const struct initcall *i = _initcalls; i < _einitcalls; i++) {
        int rc = i->call();

        if (rc == -ENODEV)
            klog(KLOG_DEBUG, "%s: no device", i->name);
        else if (rc < 0)
            klog(KLOG_ERROR, "%s failed: %d", i->name, rc);
    }
}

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
extern const struct module_param _modparam[], _emodparam[];

void initcalls_run(void)
{
    module_params_boot(_modparam, (size_t)(_emodparam - _modparam));
    for (const struct initcall *i = _initcalls; i < _einitcalls; i++) {
        int rc = i->call();

        if (rc == -ENODEV)
            klog(KLOG_DEBUG, "%s: no device", i->name);
        else if (rc < 0)
            klog(KLOG_ERROR, "%s failed: %d", i->name, rc);
    }
}

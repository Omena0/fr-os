/*
 * module.c - the modules that are loaded, and how they come and go.
 *
 * One lock lets only one task at a time load or remove. An init function may ask for more
 * modules, which the same task then loads. The list and the reference counts are under a
 * spinlock, because they are looked at from everywhere.
 */
#include "loader.h"
#include <cmdline.h>
#include <initrd.h>
#include <klog.h>
#include <kprintf.h>
#include <kstring.h>
#include <mutex.h>
#include <procfs.h>
#include <spinlock.h>
#include <symbols.h>
#include <textbuf.h>
#include <uapi/errno.h>
#include <vfs.h>
#include <vmm.h>

KLOG_SUBSYSTEM("module");

#define MODULE_DIRECTORY "/lib/modules"

/* A module that is being loaded, and the one that needs it. */
struct pending {
    const char *name;
    struct pending *parent;
};

static struct list_head modules = LIST_HEAD_INIT(modules);      /* the last one first */
static spinlock_t list_lock = SPINLOCK_INIT;
static struct mutex load_mutex = MUTEX_INIT(load_mutex);
static struct pending *loading;                                 /* under load_mutex */

/* ----------------------------------------------------------- references ----- */

bool module_get(struct module *m)
{
    bool ok = true;

    if (m) {
        u64 flags = spinlock_irqsave(&list_lock);

        ok = m->state != MODULE_GOING;
        m->refs += ok;
        spinlock_unlock_irqrestore(&list_lock, flags);
    }
    return ok;
}
EXPORT_SYMBOL(module_get);

void module_put(struct module *m)
{
    if (m) {
        u64 flags = spinlock_irqsave(&list_lock);

        m->refs--;
        spinlock_unlock_irqrestore(&list_lock, flags);
    }
}
EXPORT_SYMBOL(module_put);

/* Under load_mutex, so it stays there. */
static struct module *find(const char *name)
{
    struct module *m;

    list_for_each_entry(m, &modules, list)
        if (!strcmp(m->name, name))
            return m;
    return NULL;
}

/* Returns whether the lock has to be given back: the init function of a module may load
 * another one. */
static bool lock_modules(void)
{
    if (mutex_held(&load_mutex))
        return false;
    mutex_lock(&load_mutex);
    return true;
}

static void unlock_modules(bool locked)
{
    if (locked)
        mutex_unlock(&load_mutex);
}

/* ----------------------------------------------------------------- load ----- */

static void put_needs(struct module *const *needs, size_t count)
{
    while (count)
        module_put(needs[--count]);
}

/* Load what `names` says, separated by commas, with a reference to each. */
static int get_needs(const char *names, struct module **needs, size_t *count)
{
    while (names && *names) {
        size_t length = strcspn(names, ",");
        char name[MODULE_NAME_MAX];
        int rc;

        if (length >= sizeof(name) || *count == MODULE_NEEDS_MAX)
            return -ENOEXEC;
        memcpy(name, names, length);
        name[length] = '\0';
        names += length + (names[length] == ',');
        rc = module_request(name);
        if (rc < 0) {
            klog(KLOG_ERROR, "%s, which %s needs: error %d", name, loading->name, -rc);
            return rc;
        }
        needs[*count] = find(name);
        if (!needs[*count] || !module_get(needs[*count]))
            return -ENOENT;
        (*count)++;
    }
    return 0;
}

static void list_change(struct module *m, bool there)
{
    u64 flags = spinlock_irqsave(&list_lock);

    if (there)
        list_add(&m->list, &modules);
    else
        list_del(&m->list);
    spinlock_unlock_irqrestore(&list_lock, flags);
}

static int start(struct module *m, const char *params)
{
    int rc;

    module_params_boot(m->params, m->param_count);
    rc = module_params_parse(m->params, m->param_count, params);
    if (rc < 0)
        return rc;
    m->state = MODULE_COMING;
    list_change(m, true);
    rc = m->init();
    if (rc < 0) {
        list_change(m, false);
        klog(KLOG_INFO, "%s did not start: error %d", m->name, -rc);
        return rc;
    }
    m->state = MODULE_LIVE;
    klog(KLOG_INFO, "%s: %zu KiB at %p", m->name, m->size / 1024, m->memory);
    return 0;
}

static int load_file(const struct module_file *file, const char *params)
{
    struct module *needs[MODULE_NEEDS_MAX], *m;
    size_t need_count = 0;
    int rc = get_needs(module_file_info(file, "depends"), needs, &need_count);

    if (rc == 0)
        rc = module_place(file, needs, need_count, &m);
    if (rc < 0) {
        put_needs(needs, need_count);
        return rc;
    }
    memcpy(m->needs, needs, sizeof(needs));
    m->need_count = need_count;
    rc = start(m, params);
    if (rc < 0) {
        put_needs(needs, need_count);
        module_discard(m);
    }
    return rc;
}

static bool name_is_valid(const char *name)
{
    size_t length = strlen(name);

    if (!length || length >= MODULE_NAME_MAX)
        return false;
    for (; *name; name++)
        if (!((*name >= 'a' && *name <= 'z') || (*name >= 'A' && *name <= 'Z') ||
              (*name >= '0' && *name <= '9') || *name == '_' || *name == '-'))
            return false;
    return true;
}

int module_load(const void *image, size_t size, const char *params)
{
    struct module_file file;
    struct pending self;
    const char *abi;
    bool locked;
    int rc = module_file_open(&file, image, size);

    if (rc < 0)
        return rc;
    self.name = module_file_info(&file, "name");
    abi = module_file_info(&file, "abi");
    if (!self.name || !name_is_valid(self.name) || !abi)
        return -ENOEXEC;
    if (strcmp(abi, kernel_abi)) {
        klog(KLOG_ERROR, "%s was built for another kernel", self.name);
        return -ENOEXEC;
    }
    locked = lock_modules();
    for (struct pending *p = loading; p; p = p->parent)
        if (!strcmp(p->name, self.name))
            rc = -ELOOP;
    if (rc == 0 && find(self.name))
        rc = -EEXIST;
    if (rc == 0) {
        self.parent = loading;
        loading = &self;
        rc = load_file(&file, params);
        loading = self.parent;
    }
    unlock_modules(locked);
    return rc;
}

/* ------------------------------------------------------------- by name ------ */

static int load_from_disk(const char *name)
{
    char path[sizeof(MODULE_DIRECTORY) + MODULE_NAME_MAX + 4];
    struct vfs_path file;
    void *image = NULL;
    size_t size = 0;
    int rc;

    if (!vfs_mounted())
        return -ENOENT;
    ksnprintf(path, sizeof(path), MODULE_DIRECTORY "/%s.ko", name);
    rc = vfs_lookup(NULL, path, true, &file);
    if (rc < 0)
        return rc;
    rc = vfs_read_all(file.dentry->d_inode, &image, &size);
    vfs_path_put(&file);
    if (rc < 0)
        return rc;
    rc = module_load(image, size, "");
    kfree(image, size);
    return rc;
}

int module_request(const char *name)
{
    char entry[MODULE_NAME_MAX + 4];
    const void *image;
    size_t size;
    bool locked;
    int rc;

    if (!name_is_valid(name))
        return -ENOENT;
    locked = lock_modules();
    if (find(name)) {
        rc = 0;
    } else {
        ksnprintf(entry, sizeof(entry), "%s.ko", name);
        image = initrd_find(entry, &size);
        rc = image ? module_load(image, size, "") : load_from_disk(name);
    }
    unlock_modules(locked);
    return rc;
}
EXPORT_SYMBOL(module_request);

void modules_load_boot(void)
{
    const char *text = boot_cmdline();
    char key[32], names[256];
    bool has_value;

    while (cmdline_next(&text, key, sizeof(key), names, sizeof(names), &has_value)) {
        char *name = names, *comma;

        if (strcmp(key, "modules"))
            continue;
        do {
            int rc;

            comma = strchr(name, ',');
            if (comma)
                *comma = '\0';
            rc = *name ? module_request(name) : 0;
            if (rc < 0)
                klog(rc == -ENODEV ? KLOG_INFO : KLOG_ERROR, "%s: error %d", name, -rc);
            name = comma + 1;
        } while (comma);
    }
}

/* --------------------------------------------------------------- unload ----- */

int module_unload(const char *name)
{
    bool locked = lock_modules();
    struct module *m = find(name);
    int rc = m ? 0 : -ENOENT;

    if (m) {
        u64 flags = spinlock_irqsave(&list_lock);

        if (m->state != MODULE_LIVE || !m->exit || m->refs)
            rc = -EBUSY;
        else
            m->state = MODULE_GOING;
        spinlock_unlock_irqrestore(&list_lock, flags);
    }
    if (rc == 0) {
        m->exit();
        list_change(m, false);
        put_needs(m->needs, m->need_count);
        klog(KLOG_INFO, "%s is gone", m->name);
        module_discard(m);
    }
    unlock_modules(locked);
    return rc;
}

/* ------------------------------------------------------------ functions ----- */

bool module_find_function(u64 address, struct symbol *out)
{
    const struct module *m;

    list_for_each_entry(m, &modules, list) {
        const struct module_functions *f = m->functions;

        if (address - (u64)(uintptr_t)m->memory >= m->size)
            continue;
        for (u32 i = f->count; i-- > 0;)
            if (f->of[i].start <= address) {
                *out = (struct symbol){
                    .name = (const char *)f + f->of[i].name, .module = m->name,
                    .start = f->of[i].start, .size = f->of[i].size,
                };
                return true;
            }
    }
    return false;
}

void modules_show_functions(struct textbuf *out)
{
    u64 flags = spinlock_irqsave(&list_lock);
    const struct module *m;

    list_for_each_entry(m, &modules, list)
        for (u32 i = 0; i < m->functions->count; i++)
            text_printf(out, "%016llx t %s\t[%s]\n",
                        (unsigned long long)m->functions->of[i].start,
                        (const char *)m->functions + m->functions->of[i].name, m->name);
    spinlock_unlock_irqrestore(&list_lock, flags);
}

/* -------------------------------------------------------- /proc/modules ----- */

static void show_modules(struct textbuf *out)
{
    static const char *const states[] = {
        [MODULE_COMING] = "Loading", [MODULE_LIVE] = "Live", [MODULE_GOING] = "Unloading",
    };
    u64 flags = spinlock_irqsave(&list_lock);
    struct module *m, *user;

    list_for_each_entry(m, &modules, list) {
        bool used = false;

        text_printf(out, "%s %zu %u ", m->name, m->size, m->refs);
        list_for_each_entry(user, &modules, list)
            for (size_t i = 0; i < user->need_count; i++)
                if (user->needs[i] == m) {
                    text_printf(out, "%s,", user->name);
                    used = true;
                }
        text_printf(out, "%s %s 0x%016llx\n", used ? "" : "-", states[m->state],
                    (unsigned long long)(uintptr_t)m->memory);
    }
    spinlock_unlock_irqrestore(&list_lock, flags);
}

static int modules_proc_init(void)
{
    return procfs_add("modules", show_modules);
}

module_init(modules_proc_init);

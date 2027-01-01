/*
 * module.h - parts of the kernel that start by themselves, and can be loaded later.
 *
 * A driver or a filesystem names its init function here, and nothing else has to know
 * that it exists. The same source is either linked into the kernel or built as a module,
 * <name>.ko. docs/src/kernel/module-system.md describes how to write one.
 */
#ifndef MODULE_H
#define MODULE_H

#include <export.h>
#include <list.h>
#include <types.h>

struct textbuf;

/* Returns 0 or a negative errno, such as -ENODEV if the hardware is not there. */
typedef int (*initcall_t)(void);

/* ------------------------------------------------------------ parameters ---- */

enum module_param_type { PARAM_BOOL, PARAM_INT, PARAM_UINT, PARAM_STRING };

struct module_param {
    const char *module, *name;
    enum module_param_type type;
    u32 size;
    void *value;
};

/*
 * A variable that can be set when the module is loaded, or with <module>.<name>=<value>
 * on the command line of the kernel. It is a bool, int, u32, or an array of char. The
 * value is there before the init function runs.
 */
#define MODULE_PARAM(variable, about) \
    static const struct module_param __param_##variable \
        __attribute__((used, section(".modparam"), aligned(8))) = { \
            MODULE_NAME, #variable, \
            _Generic(&(variable), bool *: PARAM_BOOL, int *: PARAM_INT, \
                     u32 *: PARAM_UINT, default: PARAM_STRING), \
            sizeof(variable), &(variable) }; \
    MODULE_INFO(param_##variable, "param", #variable ": " about)

/* --------------------------------------------------------------- modules ---- */

#define MODULE_NAME_MAX  32
#define MODULE_NEEDS_MAX 8

enum module_state { MODULE_COMING, MODULE_LIVE, MODULE_GOING };

struct module_functions;

struct module {
    char name[MODULE_NAME_MAX];
    initcall_t init;
    void (*exit)(void);                 /* NULL if it cannot be removed */

    /* Not for the module. */
    enum module_state state;
    u32 refs;
    void *memory;
    size_t size;
    const struct kernel_symbol *exports;
    size_t export_count;
    const struct module_param *params;
    size_t param_count;
    struct module_functions *functions;         /* for symbols.h */
    struct module *needs[MODULE_NEEDS_MAX];     /* with a reference each */
    size_t need_count;
    struct list_head list;
};

#ifdef MODULE

/* What modinfo(1) shows. Ends up in the file, and is not loaded. */
#define MODULE_INFO(id, tag, text) \
    static const char __modinfo_##id[] \
        __attribute__((used, section(".modinfo"), aligned(1))) = tag "=" text

#define module_init(fn) int init_module(void) __attribute__((alias(#fn)))
#define module_exit(fn) void cleanup_module(void) __attribute__((alias(#fn)))
#define bus_initcall(fn) module_init(fn)
#define fs_initcall(fn)  module_init(fn)

/* For the `owner` of what a module registers. */
extern struct module __this_module;
#define THIS_MODULE (&__this_module)

/* The build adds a file with this to each module. */
#define MODULE_DEFINE(module_name, digest) \
    int init_module(void); \
    void cleanup_module(void) __attribute__((weak)); \
    MODULE_INFO(name, "name", module_name); \
    MODULE_INFO(abi, "abi", digest); \
    struct module __this_module __attribute__((section(".this_module"))) = { \
        .name = module_name, .init = init_module, .exit = cleanup_module }

#else /* it is part of the kernel */

#define MODULE_INFO(id, tag, text) _Static_assert(1, "")

struct initcall {
    initcall_t call;
    const char *name;
};

/* The levels run in this order. In one level, the order is that of the source paths. */
#define __INITCALL(level, fn) \
    static const struct initcall __initcall_##fn \
        __attribute__((used, section(".initcalls." #level), aligned(8))) = { fn, #fn }

#define bus_initcall(fn) __INITCALL(1, fn)      /* finds devices */
#define fs_initcall(fn)  __INITCALL(2, fn)      /* a kind of filesystem */
#define module_init(fn)  __INITCALL(3, fn)      /* everything else */
#define module_exit(fn) \
    static void (*const __exit_##fn)(void) __attribute__((unused)) = fn

#define THIS_MODULE ((struct module *)NULL)

#endif /* MODULE */

#define MODULE_DESCRIPTION(text) MODULE_INFO(description, "description", text)
/* The modules whose symbols this one uses, separated by commas. They are loaded first. */
#define MODULE_DEPENDS(names) MODULE_INFO(depends, "depends", names)

/* --------------------------------------------------- for the kernel itself -- */

/* Set the parameters of what is built in, and run all init functions. */
void initcalls_run(void);

/* Load the modules in modules=a,b of the command line. */
void modules_load_boot(void);
#define MODULE_DIRECTORY "/lib/modules"

/* The drivers of the devices that are there: those in the initrd, and after the root
 * filesystem is mounted, all others. */
void modules_load_early_devices(void);
void modules_load_devices(void);

/* A device on a bus where devices come and go. */
struct device_id {
    u16 vendor, product;
    u32 class_code;             /* as in struct pci_device */
};

/* Load all modules for this device that are not loaded yet. May sleep. */
void modules_load_for(const char *bus, const struct device_id *device);

/* Load a module from memory, with its parameters as in `a=1 b="x y"`. */
int module_load(const void *image, size_t size, const char *params);

/* Load a module by its name, from the initrd or /lib/modules. It is fine if it is there
 * already. Returns -ENOENT if there is no such module. May sleep. */
int module_request(const char *name);

/* Returns -ENOENT, or -EBUSY if it is in use or cannot be removed. */
int module_unload(const char *name);

/* Keep `m` from being removed, which is NULL for what is built in. Returns false if it is
 * on its way out already. */
bool module_get(struct module *m);
void module_put(struct module *m);

/* Set a parameter from `key=value` words. Returns -EINVAL for a bad value and -ENOENT for
 * a name that is not there. */
int module_params_parse(const struct module_param *params, size_t count, const char *text);
/* The same from the <module>.<name>=<value> words of the kernel's command line. */
void module_params_boot(const struct module_param *params, size_t count);

/* For symbols.c, which says what these do. The first one takes no lock. */
struct symbol;
struct textbuf;
bool module_find_function(u64 address, struct symbol *out);
void modules_show_functions(struct textbuf *out);

#endif /* MODULE_H */

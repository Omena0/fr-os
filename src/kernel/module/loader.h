/*
 * loader.h - turning the file of a module into memory that can run.
 */
#ifndef MODULE_LOADER_H
#define MODULE_LOADER_H

#include <elf.h>
#include <module.h>

struct module_file {
    const u8 *image;
    size_t size;
    const struct elf64_ehdr *header;
    const struct elf64_shdr *sections;      /* header->e_shnum of them */
    const char *info;                       /* .modinfo */
    size_t info_size;
};

/* Check the file, so that everything in it that is used later is inside of it. */
int module_file_open(struct module_file *file, const void *image, size_t size);

/* The value of `tag` in .modinfo, or NULL. */
const char *module_file_info(const struct module_file *file, const char *tag);

/* Copy it to module space and connect it to the kernel and to the modules in `needs`. The
 * result is in the new memory. */
int module_place(const struct module_file *file, struct module *const *needs,
                 size_t need_count, struct module **out);

/* Give back what module_place() made. */
void module_discard(struct module *m);

/* The functions of a module, by address. The names come after the last one. */
struct module_functions {
    size_t size;                /* of all of this */
    u32 count;
    struct module_function {
        u64 start;
        u32 size, name;         /* `name` is from the start of this */
    } of[];
};

/* The address of a symbol of the kernel or of one of `needs`, or NULL. */
const void *module_find_symbol(const char *name, struct module *const *needs,
                               size_t need_count);

/* Of the kernel that this is: modules are only loaded if they were built with the same
 * headers and flags. */
extern const char kernel_abi[];

#endif /* MODULE_LOADER_H */

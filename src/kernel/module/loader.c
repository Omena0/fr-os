/*
 * loader.c - turning the file of a module into memory that can run.
 *
 * A module is a relocatable object (ld -r). Its sections are put into three parts that
 * begin at a page each, so that code can be executed and not written, constants only
 * read, and data written and not executed.
 */
#include "loader.h"
#include <klog.h>
#include <kstring.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("module");

enum part { PART_CODE, PART_CONST, PART_DATA, PARTS };

static const u32 part_prot[PARTS] = {
    [PART_CODE] = VM_READ | VM_EXEC,
    [PART_CONST] = VM_READ,
    [PART_DATA] = VM_READ | VM_WRITE,
};

#define MAX_SECTIONS 256u
#define MAX_SIZE     (16u << 20)
#define NOT_LOADED   (~0ULL)

struct layout {
    const struct module_file *file;
    u64 offset[MAX_SECTIONS];           /* of each section in the memory, or NOT_LOADED */
    u64 start[PARTS + 1];
    u8 *memory;
};

/* ----------------------------------------------------------------- file ----- */

static bool in_bounds(u64 offset, u64 length, u64 total)
{
    return offset <= total && length <= total - offset;
}

static const void *contents(const struct module_file *file, const struct elf64_shdr *s)
{
    return file->image + s->sh_offset;
}

/* A table of strings that ends with a NUL, so that none runs over its end. */
static bool is_string_table(const struct module_file *file, u32 index)
{
    const struct elf64_shdr *s;

    if (index >= file->header->e_shnum)
        return false;
    s = &file->sections[index];
    return s->sh_type == SHT_STRTAB && s->sh_size &&
           !((const char *)contents(file, s))[s->sh_size - 1];
}

static const char *section_name(const struct module_file *file, const struct elf64_shdr *s)
{
    const struct elf64_shdr *names = &file->sections[file->header->e_shstrndx];

    return s->sh_name < names->sh_size
               ? (const char *)contents(file, names) + s->sh_name : "";
}

static const struct elf64_shdr *find_section(const struct module_file *file,
                                             const char *name)
{
    for (u32 i = 1; i < file->header->e_shnum; i++)
        if (!strcmp(section_name(file, &file->sections[i]), name))
            return &file->sections[i];
    return NULL;
}

int module_file_open(struct module_file *file, const void *image, size_t size)
{
    const struct elf64_ehdr *eh = image;
    const struct elf64_shdr *info;

    if (!elf_is_x86_64(image, size) || eh->e_type != ET_REL ||
        eh->e_shentsize != sizeof(struct elf64_shdr) || eh->e_shnum > MAX_SECTIONS ||
        !in_bounds(eh->e_shoff, (u64)eh->e_shnum * sizeof(struct elf64_shdr), size))
        return -ENOEXEC;
    file->image = image;
    file->size = size;
    file->header = eh;
    file->sections = (const void *)(file->image + eh->e_shoff);
    for (u32 i = 0; i < eh->e_shnum; i++) {
        const struct elf64_shdr *s = &file->sections[i];

        if (i && s->sh_type != SHT_NOBITS && !in_bounds(s->sh_offset, s->sh_size, size))
            return -ENOEXEC;
    }
    if (!is_string_table(file, eh->e_shstrndx))
        return -ENOEXEC;
    info = find_section(file, ".modinfo");
    if (!info || info->sh_type != SHT_PROGBITS || !info->sh_size ||
        ((const char *)contents(file, info))[info->sh_size - 1])
        return -ENOEXEC;
    file->info = contents(file, info);
    file->info_size = info->sh_size;
    return 0;
}

const char *module_file_info(const struct module_file *file, const char *tag)
{
    size_t length = strlen(tag);

    for (size_t at = 0; at < file->info_size; at += strlen(file->info + at) + 1) {
        const char *entry = file->info + at;

        if (!strncmp(entry, tag, length) && entry[length] == '=')
            return entry + length + 1;
    }
    return NULL;
}

/* --------------------------------------------------------------- layout ----- */

static enum part part_of(const struct elf64_shdr *s)
{
    if (s->sh_flags & SHF_EXECINSTR)
        return PART_CODE;
    return s->sh_flags & SHF_WRITE ? PART_DATA : PART_CONST;
}

static int lay_out(struct layout *l)
{
    const struct module_file *file = l->file;
    u64 at = 0;

    for (u32 i = 0; i < file->header->e_shnum; i++)
        l->offset[i] = NOT_LOADED;
    for (int part = 0; part < PARTS; part++) {
        l->start[part] = at;
        for (u32 i = 1; i < file->header->e_shnum; i++) {
            const struct elf64_shdr *s = &file->sections[i];
            u64 align = MAX(s->sh_addralign, 1ULL);

            /* Who wants to know what is in .modinfo looks at the file. */
            if (!(s->sh_flags & SHF_ALLOC) || (int)part_of(s) != part ||
                contents(file, s) == file->info)
                continue;
            if ((s->sh_flags & SHF_WRITE && s->sh_flags & SHF_EXECINSTR) ||
                align & (align - 1) || align > PAGE_SIZE || s->sh_size > MAX_SIZE)
                return -ENOEXEC;
            at = ALIGN_UP(at, align);
            l->offset[i] = at;
            at += s->sh_size;
            if (at > MAX_SIZE)
                return -E2BIG;
        }
        at = ALIGN_UP(at, PAGE_SIZE);
    }
    l->start[PARTS] = at;
    return at ? 0 : -ENOEXEC;
}

static void copy_sections(const struct layout *l)
{
    memset(l->memory, 0, l->start[PARTS]);
    for (u32 i = 1; i < l->file->header->e_shnum; i++) {
        const struct elf64_shdr *s = &l->file->sections[i];

        if (l->offset[i] != NOT_LOADED && s->sh_type != SHT_NOBITS)
            memcpy(l->memory + l->offset[i], contents(l->file, s), s->sh_size);
    }
}

static void protect(const struct layout *l)
{
    virt_addr_t base = (virt_addr_t)(uintptr_t)l->memory;

    for (int part = 0; part < PARTS; part++)
        if (l->start[part] < l->start[part + 1])
            vmm_protect_range(kernel_pgd, base + l->start[part],
                              base + l->start[part + 1], part_prot[part]);
}

/* -------------------------------------------------------------- symbols ----- */

/* From link.ld. */
extern const struct kernel_symbol _ksymtab[], _eksymtab[];

static const void *find_export(const struct kernel_symbol *symbols, size_t count,
                               const char *name)
{
    for (size_t i = 0; i < count; i++)
        if (!strcmp(symbols[i].name, name))
            return symbols[i].address;
    return NULL;
}

const void *module_find_symbol(const char *name, struct module *const *needs,
                               size_t need_count)
{
    const void *address = find_export(_ksymtab, (size_t)(_eksymtab - _ksymtab), name);

    for (size_t i = 0; !address && i < need_count; i++)
        address = find_export(needs[i]->exports, needs[i]->export_count, name);
    return address;
}

struct symbol_table {
    const struct elf64_sym *symbols;
    size_t count;
    const char *names;
    size_t names_size;
};

static int open_symbols(const struct module_file *file, u32 index, struct symbol_table *out)
{
    const struct elf64_shdr *s = &file->sections[index], *names;

    if (index >= file->header->e_shnum || s->sh_type != SHT_SYMTAB ||
        !is_string_table(file, s->sh_link))
        return -ENOEXEC;
    names = &file->sections[s->sh_link];
    out->symbols = contents(file, s);
    out->count = s->sh_size / sizeof(struct elf64_sym);
    out->names = contents(file, names);
    out->names_size = names->sh_size;
    return 0;
}

static int symbol_value(const struct layout *l, const struct symbol_table *table, u32 index,
                        struct module *const *needs, size_t need_count, u64 *out)
{
    const struct elf64_sym *sym = &table->symbols[index];
    const char *name;

    if (index >= table->count || sym->st_name >= table->names_size)
        return -ENOEXEC;
    name = table->names + sym->st_name;
    if (sym->st_shndx == SHN_ABS) {
        *out = sym->st_value;
        return 0;
    }
    if (sym->st_shndx == SHN_UNDEF) {
        *out = (u64)(uintptr_t)module_find_symbol(name, needs, need_count);
        if (*out || ELF_ST_BIND(sym->st_info) == STB_WEAK)
            return 0;
        klog(KLOG_ERROR, "nothing has the symbol %s", name);
        return -ENOENT;
    }
    if (sym->st_shndx >= l->file->header->e_shnum ||
        l->offset[sym->st_shndx] == NOT_LOADED)
        return -ENOEXEC;
    *out = (u64)(uintptr_t)l->memory + l->offset[sym->st_shndx] + sym->st_value;
    return 0;
}

/* ---------------------------------------------------------- relocations ----- */

static int relocate_one(u8 *at, u64 room, u32 type, u64 value)
{
    size_t width = type == R_X86_64_64 || type == R_X86_64_PC64 ? 8 : 4;

    if (room < width)
        return -ENOEXEC;
    switch (type) {
    case R_X86_64_64:
        break;
    case R_X86_64_PC64:
        value -= (u64)(uintptr_t)at;
        break;
    case R_X86_64_PC32:
    case R_X86_64_PLT32:
        value -= (u64)(uintptr_t)at;
        /* fall through */
    case R_X86_64_32S:
        if ((s64)value != (s32)value)
            return -ENOEXEC;
        break;
    case R_X86_64_32:
        if (value != (u32)value)
            return -ENOEXEC;
        break;
    default:
        klog(KLOG_ERROR, "relocation type %u is not supported", type);
        return -ENOEXEC;
    }
    memcpy(at, &value, width);
    return 0;
}

static int relocate_section(const struct layout *l, const struct elf64_shdr *s,
                            struct module *const *needs, size_t need_count)
{
    const struct elf64_rela *rela = contents(l->file, s);
    struct symbol_table table;
    u64 target_size;
    int rc = open_symbols(l->file, s->sh_link, &table);

    if (rc < 0)
        return rc;
    target_size = l->file->sections[s->sh_info].sh_size;
    for (size_t i = 0; i < s->sh_size / sizeof(*rela); i++) {
        u64 offset = rela[i].r_offset, value;

        if (offset >= target_size)
            return -ENOEXEC;
        rc = symbol_value(l, &table, ELF_R_SYM(rela[i].r_info), needs, need_count, &value);
        if (rc == 0)
            rc = relocate_one(l->memory + l->offset[s->sh_info] + offset,
                              target_size - offset, ELF_R_TYPE(rela[i].r_info),
                              value + (u64)rela[i].r_addend);
        if (rc < 0)
            return rc;
    }
    return 0;
}

static int relocate(const struct layout *l, struct module *const *needs, size_t need_count)
{
    for (u32 i = 1; i < l->file->header->e_shnum; i++) {
        const struct elf64_shdr *s = &l->file->sections[i];
        int rc;

        if (s->sh_type != SHT_RELA)
            continue;
        if (s->sh_info >= l->file->header->e_shnum)
            return -ENOEXEC;
        if (l->offset[s->sh_info] == NOT_LOADED)
            continue;
        rc = relocate_section(l, s, needs, need_count);
        if (rc < 0)
            return rc;
    }
    return 0;
}

/* ---------------------------------------------------------------- place ----- */

/* Where the section `name` is in the memory, or NULL. */
static void *placed(const struct layout *l, const char *name, size_t *size)
{
    const struct elf64_shdr *s = find_section(l->file, name);

    *size = 0;
    if (!s || l->offset[s - l->file->sections] == NOT_LOADED)
        return NULL;
    *size = s->sh_size;
    return l->memory + l->offset[s - l->file->sections];
}

static const char *symbol_name(const struct symbol_table *table, size_t i)
{
    u32 at = table->symbols[i].st_name;

    return at < table->names_size ? table->names + at : "";
}

static bool is_function(const struct layout *l, const struct symbol_table *table, size_t i)
{
    const struct elf64_sym *s = &table->symbols[i];

    return ELF_ST_TYPE(s->st_info) == STT_FUNC && s->st_shndx < l->file->header->e_shnum &&
           l->offset[s->st_shndx] != NOT_LOADED;
}

static u64 start_of(const struct layout *l, const struct elf64_sym *s)
{
    return (u64)(uintptr_t)l->memory + l->offset[s->st_shndx] + s->st_value;
}

/* Keep the names and places of the functions. */
static int list_functions(const struct layout *l, struct module *m)
{
    const struct module_file *file = l->file;
    struct module_functions *list;
    struct symbol_table table = { 0 };
    size_t count = 0, text = 0, size;
    u32 n = 0;

    for (u32 i = 1; i < file->header->e_shnum; i++)
        if (file->sections[i].sh_type == SHT_SYMTAB) {
            int rc = open_symbols(file, i, &table);

            if (rc < 0)
                return rc;
        }
    for (size_t i = 0; i < table.count; i++)
        if (is_function(l, &table, i)) {
            count++;
            text += strlen(symbol_name(&table, i)) + 1;
        }
    size = sizeof(*list) + count * sizeof(list->of[0]) + text;
    list = vmalloc(size);
    if (!list)
        return -ENOMEM;
    list->size = size;
    text = size - text;
    for (size_t i = 0; i < table.count; i++) {
        const struct elf64_sym *s = &table.symbols[i];
        struct module_function f;
        size_t length;
        u32 at = n;

        if (!is_function(l, &table, i))
            continue;
        while (at && list->of[at - 1].start > start_of(l, s))
            at--;
        /* init_module is another name for a function that came before. */
        if (at && list->of[at - 1].start == start_of(l, s))
            continue;
        length = strlen(symbol_name(&table, i)) + 1;
        f = (struct module_function){
            .start = start_of(l, s),
            .size = (u32)s->st_size, .name = (u32)text,
        };
        memcpy((char *)list + text, symbol_name(&table, i), length);
        text += length;
        for (u32 k = n; k > at; k--)
            list->of[k] = list->of[k - 1];
        list->of[at] = f;
        n++;
    }
    list->count = n;
    m->functions = list;
    return 0;
}

void module_discard(struct module *m)
{
    vfree(m->functions);
    vfree(m->memory);           /* and with it `m` */
}

static int describe(const struct layout *l, struct module **out)
{
    size_t size;
    struct module *m = placed(l, ".this_module", &size);

    if (!m || size != sizeof(*m) || !m->init)
        return -ENOEXEC;
    m->memory = l->memory;
    m->size = l->start[PARTS];
    m->exports = placed(l, ".ksymtab", &size);
    m->export_count = size / sizeof(*m->exports);
    m->params = placed(l, ".modparam", &size);
    m->param_count = size / sizeof(*m->params);
    *out = m;
    return list_functions(l, m);
}

int module_place(const struct module_file *file, struct module *const *needs,
                 size_t need_count, struct module **out)
{
    struct layout *l = kmalloc(sizeof(*l));
    int rc;

    if (!l)
        return -ENOMEM;
    l->file = file;
    rc = lay_out(l);
    if (rc == 0) {
        l->memory = vmalloc_module(l->start[PARTS]);
        rc = l->memory ? 0 : -ENOMEM;
    }
    if (rc == 0) {
        copy_sections(l);
        rc = relocate(l, needs, need_count);
        if (rc == 0)
            rc = describe(l, out);
        if (rc == 0)
            protect(l);
        else
            vfree(l->memory);
    }
    kfree(l, sizeof(*l));
    return rc;
}

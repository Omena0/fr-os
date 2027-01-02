/*
 * modinfo.c - what is in the file of a module.
 */
#include "util.h"
#include <args.h>
#include <elf.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Read `size` bytes at `offset`, or return NULL. */
static void *read_at(int fd, unsigned long long offset, size_t size)
{
    char *data = malloc(size + 1);

    if (data && pread(fd, data, size, (off_t)offset) != (ssize_t)size) {
        free(data);
        return NULL;
    }
    if (data)
        data[size] = '\0';
    return data;
}

static int print_info(int fd)
{
    Elf64_Ehdr *eh = read_at(fd, 0, sizeof(*eh));
    Elf64_Shdr *sections;
    char *names, *info;

    if (!eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_type != ET_REL ||
        eh->e_shstrndx >= eh->e_shnum)
        return -1;
    sections = read_at(fd, eh->e_shoff, eh->e_shnum * sizeof(*sections));
    if (!sections)
        return -1;
    names = read_at(fd, sections[eh->e_shstrndx].sh_offset, sections[eh->e_shstrndx].sh_size);
    if (!names)
        return -1;
    for (int i = 1; i < eh->e_shnum; i++) {
        if (sections[i].sh_name >= sections[eh->e_shstrndx].sh_size ||
            strcmp(names + sections[i].sh_name, ".modinfo"))
            continue;
        info = read_at(fd, sections[i].sh_offset, sections[i].sh_size);
        for (size_t at = 0; info && at < sections[i].sh_size; at += strlen(info + at) + 1) {
            size_t tag = strcspn(info + at, "=");

            if (info[at + tag])
                printf("%-12.*s %s\n", (int)tag, info + at, info + at + tag + 1);
        }
        return 0;
    }
    return -1;
}

static const struct arg_program program = {
    .name = "modinfo", .operands = "name|file.ko",
    .summary = "Print what is in the file of a module.",
    .min = 1, .max = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    char path[256];
    int fd, rc;

    args_parse(&program, argc, &argv);
    snprintf(path, sizeof(path), strchr(argv[0], '/') || strstr(argv[0], ".ko")
             ? "%s" : "/lib/modules/%s.ko", argv[0]);
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        cu_perror("modinfo", path);
        return 1;
    }
    rc = print_info(fd);
    if (rc < 0)
        fprintf(stderr, "modinfo: %s is not a module\n", path);
    close(fd);
    return rc < 0;
}

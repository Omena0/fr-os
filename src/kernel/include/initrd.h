/*
 * initrd.h - the files that are linked into the kernel, packed by tools/initrd.py: what
 * is needed before there is a root filesystem.
 */
#ifndef INITRD_H
#define INITRD_H

#include <types.h>

/* The contents of a file, or NULL if there is none with this name. */
const void *initrd_find(const char *name, size_t *size);

#endif /* INITRD_H */

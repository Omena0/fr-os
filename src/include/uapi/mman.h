/*
 * uapi/mman.h - constants of mmap(2) and its relatives. The values are those of Linux.
 */
#ifndef UAPI_MMAN_H
#define UAPI_MMAN_H

#define PROT_NONE       0x0
#define PROT_READ       0x1
#define PROT_WRITE      0x2
#define PROT_EXEC       0x4

#define MAP_SHARED          0x01
#define MAP_PRIVATE         0x02
#define MAP_SHARED_VALIDATE 0x03
#define MAP_FIXED           0x10        /* exactly there, instead of what is there */
#define MAP_ANONYMOUS       0x20
#define MAP_GROWSDOWN       0x0100
#define MAP_POPULATE        0x8000
#define MAP_STACK           0x20000
#define MAP_HUGETLB         0x40000
#define MAP_FIXED_NOREPLACE 0x100000    /* exactly there, or EEXIST */

/* msync(2) */
#define MS_ASYNC        1
#define MS_INVALIDATE   2
#define MS_SYNC         4

#define MREMAP_MAYMOVE      1
#define MREMAP_FIXED        2

#define MADV_NORMAL     0
#define MADV_RANDOM     1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED   3
#define MADV_DONTNEED   4

#endif /* UAPI_MMAN_H */

/*
 * percpu_offsets.h - where assembly code finds what it needs in struct percpu_data.
 * percpu.c asserts that they are right.
 */
#ifndef PERCPU_OFFSETS_H
#define PERCPU_OFFSETS_H

#define PERCPU_SELF          8
#define PERCPU_KSTACK_TOP    16
#define PERCPU_USER_RSP      24
#define PERCPU_RET_TO_USER   32

#endif /* PERCPU_OFFSETS_H */

/*
 * fpu.h - the registers of the x87, SSE, AVX and AVX-512. The kernel uses none of them, so they
 * are always those of the current program, and every task switch exchanges them.
 */
#ifndef FPU_H
#define FPU_H

#include <types.h>

/* Let programs use what the processor has. */
void fpu_init(void);

/* A place for the registers of a task, or NULL. */
void *fpu_alloc(void);
void fpu_free(void *state);

void fpu_save(void *state);
void fpu_restore(const void *state);

/* Load what a program starts with. */
void fpu_reset(void);

/* The registers in the memory of a program, for a signal. The address is a multiple of
 * FPU_USER_ALIGN. What comes back can be anything, and is made harmless. False if there is no
 * such memory. */
#define FPU_USER_ALIGN 64
size_t fpu_user_size(void);
bool fpu_save_to_user(u64 address);
bool fpu_restore_from_user(u64 address);

#endif /* FPU_H */

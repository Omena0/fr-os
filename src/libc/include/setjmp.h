/* setjmp.h - jumps out of functions. */
#ifndef SETJMP_H
#define SETJMP_H

#include <signal.h>

/* rbx, rbp, r12 to r15, rsp and the address to go to. setjmp.S knows this order. */
typedef struct {
    unsigned long registers[8];
    unsigned long has_mask;     /* of signals, for sigsetjmp() */
    sigset_t mask;
} jmp_buf[1];
typedef jmp_buf sigjmp_buf;

int setjmp(jmp_buf env) __attribute__((returns_twice));
int _setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int value) __attribute__((noreturn));
void _longjmp(jmp_buf env, int value) __attribute__((noreturn));
int sigsetjmp(sigjmp_buf env, int save_mask) __attribute__((returns_twice));
void siglongjmp(sigjmp_buf env, int value) __attribute__((noreturn));

#define setjmp setjmp
#define sigsetjmp sigsetjmp

#endif /* SETJMP_H */

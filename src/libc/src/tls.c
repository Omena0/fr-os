/*
 * tls.c - thread-local storage.
 *
 * The program file has the values that the variables of each thread start with, in its PT_TLS
 * segment. Every thread has a copy, and the variables are at fixed distances below the thread
 * pointer, the FS base. What is there is the thread pointer itself, which is how a program finds
 * the address of such a variable.
 */
#include <elf.h>
#include <stdint.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <uapi/syscall.h>
#include "thread_impl.h"

/* Room from the thread pointer on: only for the pointer, but compilers can expect more there. */
#define BEHIND 64
#define ALIGNMENT_MIN 64

extern long __syscall1(long number, long a);
extern long __syscall2(long number, long a, long b);
extern long __syscall3(long number, long a, long b, long c);
extern long __syscall6(long number, long a, long b, long c, long d, long e, long f);

static struct {
    const void *start;
    size_t filled, size;        /* what the file has, and with the zeros after it */
    size_t alignment;
} image = { .alignment = ALIGNMENT_MIN };

/* There is nowhere to return to, and errno is a thread-local variable. */
static __attribute__((noreturn)) void fail(const char *message)
{
    __syscall3(SYS_write, 2, (long)message, (long)strlen(message));
    for (;;)
        __syscall1(SYS_exit_group, 127);
}

static void find_image(void)
{
    const Elf64_Phdr *header = (const Elf64_Phdr *)getauxval(AT_PHDR);
    size_t count = (size_t)getauxval(AT_PHNUM);

    for (; header && count--; header++) {
        size_t alignment = header->p_align ? header->p_align : 1;

        if (header->p_type != PT_TLS)
            continue;
        image.start = (const void *)header->p_vaddr;
        image.filled = header->p_filesz;
        if (alignment > image.alignment)
            image.alignment = alignment;
        /* The linker counts from the end of this, aligned as the segment says. */
        image.size = (header->p_memsz + alignment - 1) & -alignment;
    }
}

size_t __tls_size(void)
{
    return image.size + image.alignment + BEHIND;
}

void *__tls_place(void *memory)
{
    uintptr_t pointer = ((uintptr_t)memory + image.size + image.alignment - 1) &
                        -(uintptr_t)image.alignment;

    memcpy((char *)pointer - image.size, image.start, image.filled);
    *(uintptr_t *)pointer = pointer;
    return (void *)pointer;
}

void __tls_start(void)
{
    static char small[1024];
    void *memory = small;

    find_image();
    if (__tls_size() > sizeof(small)) {
        memory = (void *)__syscall6(SYS_mmap, 0, (long)__tls_size(), PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if ((long)memory < 0)
            fail("libc: there is no memory for thread-local variables\n");
    }
    if (__syscall2(SYS_arch_prctl, ARCH_SET_FS, (long)__tls_place(memory)) < 0)
        fail("libc: the thread pointer cannot be set\n");
}

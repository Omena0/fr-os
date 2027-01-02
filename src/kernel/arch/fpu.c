/*
 * fpu.c - the registers that the kernel does not use itself. See docs/src/kernel/context-switching.md.
 *
 * XSAVE stores them if the processor has it, and FXSAVE the x87 and SSE otherwise. An image of
 * XSAVE starts with one of FXSAVE.
 */
#include <types.h>
#include <cpu_features.h>
#include <fpu.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <mm.h>
#include <panic.h>
#include <task.h>
#include <uapi/ucontext.h>

KLOG_SUBSYSTEM("fpu");

/* The bits of XCR0. The processor has more of them, but programs have to ask for some, and others
 * are not registers. */
#define XSTATE_X87      (1u << 0)
#define XSTATE_SSE      (1u << 1)
#define XSTATE_AVX      (1u << 2)
#define XSTATE_AVX512   (7u << 5)       /* the masks, and two parts of the ZMM registers */

#define CPUID_XSTATE    0x0D
#define STATE_MAX       2752            /* all of the above, rounded up */
#define MXCSR_USABLE    0xFFFFu         /* other bits are a general protection fault */

struct fpu_state {
    struct _libc_fpstate legacy;
    /* From here on only for XSAVE. */
    u64 present;                        /* what is not, gets its initial value */
    u64 zero[7];
    u8 extended[];
};

_Static_assert(offsetof(struct fpu_state, present) == 512, "what the CPU expects");

/* What Linux leaves at the end of the legacy part in the frame of a signal, to tell that there is
 * more after it. */
struct user_note {
    u32 magic, size;
    u64 features;
    u32 state_size, reserved[7];
};

#define USER_NOTE_AT    464
#define USER_MAGIC      0x46505853u     /* in the note, */
#define USER_MAGIC_END  0x46505845u     /* and behind the state */

static u32 features;                    /* in XCR0, or 0 without XSAVE */
static u32 state_size = sizeof(struct _libc_fpstate);

static u32 usable_features(void)
{
    u32 has, size, c, d;

    cpuid(CPUID_XSTATE, 0, &has, &size, &c, &d);
    has &= XSTATE_X87 | XSTATE_SSE | XSTATE_AVX | XSTATE_AVX512;
    if ((has & XSTATE_AVX512) != XSTATE_AVX512 || !(has & XSTATE_AVX))
        has &= ~XSTATE_AVX512;
    return has;
}

void fpu_init(void)
{
    u32 a, c, d;

    /* Exceptions of the x87 and of SSE have vectors of their own. Without these bits they are an
     * interrupt of the old PC and an invalid instruction. */
    write_cr0((read_cr0() & ~(u64)(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE);
    write_cr4(read_cr4() | CR4_OSFXSR | CR4_OSXMMEXCPT);

    if (cpu_has(CPU_FEATURE_XSAVE)) {
        write_cr4(read_cr4() | CR4_OSXSAVE);
        features = usable_features();
        asm volatile("xsetbv" :: "c"(0), "a"(features), "d"(0));
        cpuid(CPUID_XSTATE, 0, &a, &state_size, &c, &d);
        if (state_size > STATE_MAX)
            panic("fpu: %u bytes of registers for the features %#x", state_size, features);
    }
    fpu_reset();
    klog(KLOG_INFO, "%s, %u bytes for each task", features & XSTATE_AVX512 ? "AVX-512" :
         features & XSTATE_AVX ? "AVX" : "SSE", state_size);
}

/* The byte before the state says how far it is from the start of the block. */
void *fpu_alloc(void)
{
    u8 *block = kmalloc_zeroed(state_size + FPU_USER_ALIGN), *state;

    if (!block)
        return NULL;
    state = (u8 *)ALIGN_DOWN((u64)(uintptr_t)block + FPU_USER_ALIGN, FPU_USER_ALIGN);
    state[-1] = (u8)(state - block);
    return state;
}

void fpu_free(void *state)
{
    if (state)
        kfree((u8 *)state - ((u8 *)state)[-1], state_size + FPU_USER_ALIGN);
}

/* Not XSAVEOPT: it leaves out what has not changed since an XRSTOR from the same address, also
 * if that memory belonged to another task then. */
void fpu_save(void *state)
{
    if (features)
        asm volatile("xsave64 (%0)" :: "r"(state), "a"(features), "d"(0) : "memory");
    else
        asm volatile("fxsave64 (%0)" :: "r"(state) : "memory");
}

void fpu_restore(const void *state)
{
    if (features)
        asm volatile("xrstor64 (%0)" :: "r"(state), "a"(features), "d"(0) : "memory");
    else
        asm volatile("fxrstor64 (%0)" :: "r"(state) : "memory");
}

void fpu_reset(void)
{
    /* All exceptions are masked, and the x87 calculates with its full precision. */
    static const struct fpu_state initial __attribute__((aligned(64))) = {
        .legacy = { .cwd = 0x037F, .mxcsr = 0x1F80 },
    };

    fpu_restore(&initial);
}

/* ------------------------------------------------- in a signal's frame ------ */

size_t fpu_user_size(void)
{
    return features ? state_size + sizeof(u32) : state_size;
}

bool fpu_save_to_user(u64 address)
{
    /* Its own place is free as long as it runs. A switch meanwhile writes the same there. */
    void *state = current_task()->fpu_state;
    const struct user_note note = {
        .magic = USER_MAGIC, .size = (u32)fpu_user_size(),
        .features = features, .state_size = state_size,
    };
    const u32 end = USER_MAGIC_END;

    fpu_save(state);
    return copy_to_user(address, state, state_size) >= 0 &&
           (!features || (copy_to_user(address + USER_NOTE_AT, &note, sizeof(note)) >= 0 &&
                          copy_to_user(address + state_size, &end, sizeof(end)) >= 0));
}

bool fpu_restore_from_user(u64 address)
{
    u8 buffer[STATE_MAX] __attribute__((aligned(FPU_USER_ALIGN)));
    struct fpu_state *state = (void *)buffer;
    struct user_note note;
    u32 end = 0;

    if (copy_from_user(&state->legacy, address, sizeof(state->legacy)) < 0)
        return false;
    memcpy(&note, buffer + USER_NOTE_AT, sizeof(note));
    if (features && note.magic == USER_MAGIC && note.state_size == state_size &&
        copy_from_user(&end, address + state_size, sizeof(end)) >= 0 && end == USER_MAGIC_END) {
        if (copy_from_user(&state->present, address + sizeof(state->legacy),
                           state_size - sizeof(state->legacy)) < 0)
            return false;
        state->present &= features;
    } else {
        state->present = XSTATE_X87 | XSTATE_SSE;
    }
    memset(state->zero, 0, sizeof(state->zero));
    state->legacy.mxcsr &= MXCSR_USABLE;
    fpu_restore(state);
    return true;
}

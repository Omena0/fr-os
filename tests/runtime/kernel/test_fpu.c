/*
 * test_fpu.c - the registers of SSE, AVX and AVX-512 belong to one program. What the processor
 * does not have is not tested.
 */
#include "test_framework.h"
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define REGISTERS 40

/* A register is at the start of each row. The last 8 rows are the masks of AVX-512. */
typedef uint8_t image[REGISTERS][64];

/* Load all registers from `in`, count down from `loops`, and store them in `out`. */
void hold_sse(const image in, image out, long loops);
void hold_if_avx(const image in, image out, long loops);
void hold_zmm_if_avx(const image in, image out, long loops);
void clear_if_avx(void);

#define HOLD(name, load, store)                                         \
    asm(".text\n .globl " name "\n" name ":\n" load                     \
        "1: dec %rdx\n    jnz 1b\n" store "    ret\n")
#define LOW16 "0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15"
#define HIGH16 "16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31"
#define MOVE(numbers, from, to) ".irp n," numbers "\n" from ", " to "\n.endr\n"

HOLD("hold_sse", MOVE(LOW16, "movdqu \\n*64(%rdi)", "%xmm\\n"),
     MOVE(LOW16, "movdqu %xmm\\n", "\\n*64(%rsi)"));
HOLD("hold_if_avx", MOVE(LOW16, "vmovdqu \\n*64(%rdi)", "%ymm\\n"),
     MOVE(LOW16, "vmovdqu %ymm\\n", "\\n*64(%rsi)") "vzeroupper\n");
HOLD("hold_zmm_if_avx",
     MOVE(LOW16 "," HIGH16, "vmovdqu64 \\n*64(%rdi)", "%zmm\\n")
     MOVE("1,2,3,4,5,6,7", "kmovw (32+\\n)*64(%rdi)", "%k\\n"),
     MOVE(LOW16 "," HIGH16, "vmovdqu64 %zmm\\n", "\\n*64(%rsi)")
     MOVE("1,2,3,4,5,6,7", "kmovw %k\\n", "(32+\\n)*64(%rsi)") "vzeroupper\n");
asm(".text\n .globl clear_if_avx\nclear_if_avx:\n vzeroall\n ret\n");

static const struct kind {
    const char *name;
    void (*hold)(const image, image, long);
    int registers, bytes, masks;
    uint64_t needs;             /* in XCR0 */
} kinds[] = {
    { "SSE", hold_sse, 16, 16, 0, 0 },
    { "AVX", hold_if_avx, 16, 32, 0, 0x6 },
    { "AVX-512", hold_zmm_if_avx, 32, 64, 7, 0xE6 },
};

static uint64_t enabled(void)
{
    uint32_t a = 1, b, c = 0, d;

    asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(c & 1u << 27))
        return 0;
    asm volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    return a;
}

static bool is_usable(const struct kind *k)
{
    return (enabled() & k->needs) == k->needs;
}

static void fill(const struct kind *k, image in, int seed)
{
    memset(in, 0, sizeof(image));
    for (int i = 0; i < k->registers; i++)
        for (int j = 0; j < k->bytes; j++)
            in[i][j] = (uint8_t)(seed * 37 + i * 5 + j + 1);
    for (int i = 1; i <= k->masks; i++)
        in[32 + i][0] = (uint8_t)(seed * 11 + i);
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool survives(const struct kind *k, int seed, long ms)
{
    long end = now_ms() + ms;
    image in, out;

    fill(k, in, seed);
    do {
        memset(out, 0, sizeof(out));
        k->hold(in, out, 1000000);
        if (memcmp(in, out, sizeof(in)))
            return false;
    } while (now_ms() < end);
    return true;
}

/* Programs that compute at the same time, of all kinds. */
static int test_switches(void)
{
    enum { EACH = 2, KINDS = sizeof(kinds) / sizeof(kinds[0]) };
    pid_t pids[KINDS][EACH];
    int failed[KINDS] = { 0 };

    for (int k = 0; k < KINDS; k++)
        for (int i = 0; i < EACH; i++) {
            pids[k][i] = fork();
            if (!pids[k][i])
                _exit(is_usable(&kinds[k]) && !survives(&kinds[k], 10 * k + i, 300));
        }
    for (int k = 0; k < KINDS; k++)
        for (int i = 0; i < EACH; i++) {
            int status = -1;

            waitpid(pids[k][i], &status, 0);
            failed[k] |= status;
        }
    for (int k = 0; k < KINDS; k++)
        TEST_ASSERT_EQ(failed[k], 0, kinds[k].name);
    return TEST_PASS;
}

static volatile int interrupted, seen_upper;

static void on_alarm(int sig, siginfo_t *info, void *context)
{
    const mcontext_t *m = &((ucontext_t *)context)->uc_mcontext;

    (void)sig;
    (void)info;
    interrupted++;
    /* The upper halves of AVX are behind the 512 bytes of FXSAVE and a header of 64. */
    if (enabled() & 4) {
        int upper = ((const uint8_t *)m->fpregs)[576 + 3 * 16];

        if (upper)              /* it is 0 between two calls of hold() */
            seen_upper = upper;
        clear_if_avx();
    }
}

static int test_handlers(void)
{
    struct sigaction act = { .sa_sigaction = on_alarm, .sa_flags = SA_SIGINFO };
    struct itimerval often = { { 0, 10000 }, { 0, 10000 } }, never = { 0 };
    bool kept[3] = { true, true, true };
    int upper = 0;

    sigaction(SIGALRM, &act, NULL);
    setitimer(ITIMER_REAL, &often, NULL);
    for (int i = 0; i < 3; i++) {
        interrupted = 0;
        while (is_usable(&kinds[i]) && kept[i] && interrupted < 3)
            kept[i] = survives(&kinds[i], i, 20);
        if (i == 1)
            upper = seen_upper;
    }
    setitimer(ITIMER_REAL, &never, NULL);
    signal(SIGALRM, SIG_DFL);
    for (int i = 0; i < 3; i++)
        TEST_ASSERT(kept[i], kinds[i].name);
    if (is_usable(&kinds[1]))
        TEST_ASSERT_EQ(upper, 37 + 3 * 5 + 16 + 1, "the handler sees the upper half of ymm3");
    return TEST_PASS;
}

/* Programs look at CPUID, and then at XCR0. */
static int test_enabled(void)
{
    uint32_t a = 1, b, c = 0, d;

    TEST_ASSERT((enabled() & 1) || !enabled(), "the x87 is always on");
    asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if ((c & 1u << 26) && (c & 1u << 28))
        TEST_ASSERT_EQ(enabled() & 6, 6, "a processor with AVX has it on");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "switches", test_switches, false },
    { "handlers", test_handlers, false },
    { "enabled", test_enabled, false },
};

struct test_suite test_fpu = {
    .name = "FPU",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};

/*
 * test_userspace.c - Userspace libc and syscall tests
 *
 * Tests for libc functions and syscalls from userspace.
 */

#include "test_framework.h"
#include <gfx.h>
#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <libgen.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>

/* errno values from libc */
#define ENOMEM      12
#define EINVAL      22

/* strcpy/strncpy/strcat/strncat used to be defined here because libc lacked
 * them; they now live in libc and the tests below cover them. */

/* ===== String functions ===== */

static int test_strlen_basic(void) {
    const char *s = "hello";
    size_t len = strlen(s);
    TEST_ASSERT_EQ(len, 5, "strlen should return length of string");
    return TEST_PASS;
}

static int test_strnlen_basic(void) {
    const char *s = "hello world";
    size_t len = strnlen(s, 5);
    TEST_ASSERT_EQ(len, 5, "strnlen with limit should return limited length");
    
    len = strnlen(s, 100);
    TEST_ASSERT_EQ(len, 11, "strnlen without limit should return full length");
    return TEST_PASS;
}

static int test_strcmp_basic(void) {
    TEST_ASSERT_EQ(strcmp("abc", "abc"), 0, "strcmp should return 0 for equal strings");
    TEST_ASSERT_LT(strcmp("a", "b"), 0, "strcmp should return negative for 'a' < 'b'");
    TEST_ASSERT_GT(strcmp("b", "a"), 0, "strcmp should return positive for 'b' > 'a'");
    return TEST_PASS;
}

static int test_strncmp_basic(void) {
    TEST_ASSERT_EQ(strncmp("abc", "abc", 3), 0, "strncmp should return 0 for equal strings");
    TEST_ASSERT_LT(strncmp("ab", "ac", 2), 0, "strncmp should return negative for 'ab' < 'ac'");
    TEST_ASSERT_GT(strncmp("ac", "ab", 2), 0, "strncmp should return positive for 'ac' > 'ab'");
    TEST_ASSERT_EQ(strncmp("ab", "abc", 2), 0, "strncmp should truncate comparison");
    return TEST_PASS;
}

static int test_strcpy_basic(void) {
    char dst[20];
    const char *src = "hello";
    char *ret = strcpy(dst, src);
    TEST_ASSERT(ret == dst, "strcpy should return dst");
    TEST_ASSERT_EQ(strcmp(dst, src), 0, "strcpy should copy string");
    return TEST_PASS;
}

static int test_strncpy_basic(void) {
    char dst[20];
    const char *src = "hello world";
    char *ret = strncpy(dst, src, 5);
    TEST_ASSERT(ret == dst, "strncpy should return dst");
    TEST_ASSERT_EQ(strlen(dst), 5, "strncpy should copy at most 5 chars");
    TEST_ASSERT_EQ(dst[5], '\0', "strncpy should null-terminate");
    return TEST_PASS;
}

static int test_strdup_basic(void) {
    char *s = strdup("hello");
    TEST_ASSERT(s != NULL, "strdup should allocate memory");
    TEST_ASSERT_EQ(strcmp(s, "hello"), 0, "strdup should copy string");
    free(s);
    return TEST_PASS;
}

static int test_strchr_basic(void) {
    const char *s = "hello world";
    char *ret = strchr(s, 'o');
    TEST_ASSERT_EQ(ret - s, 4, "strchr should find 'o' at position 4");
    TEST_ASSERT(strchr(s, 'x') == NULL, "strchr should return NULL for not found");
    return TEST_PASS;
}

static int test_strstr_basic(void) {
    const char *s = "hello world";
    const char *ret = strstr(s, "lo wo");
    TEST_ASSERT_EQ(ret - s, 3, "strstr should find substring at position 3");
    TEST_ASSERT(strstr(s, "not") == NULL, "strstr should return NULL for not found");
    return TEST_PASS;
}

static int test_strchr_null(void) {
    const char *s = "hello";
    char *ret = strchr(s, '\0');
    TEST_ASSERT_EQ(ret - s, 5, "strchr should find null at end");
    return TEST_PASS;
}

/* ===== Memory functions ===== */

static int test_memcpy_basic(void) {
    char src[20] = "hello";
    char dst[20];
    void *ret = memcpy(dst, src, 6);
    TEST_ASSERT_EQ((long long)ret, (long long)dst, "memcpy should return dst");
    TEST_ASSERT_EQ(strcmp(dst, src), 0, "memcpy should copy memory");
    return TEST_PASS;
}

static int test_memmove_overlap_basic(void) {
    char src[] = "abcdefghij";
    char dst[20];
    memcpy(dst, src, 11);
    
    memmove(dst + 3, dst + 1, 5);
    TEST_ASSERT_EQ(memcmp(dst + 3, "bcdef", 5), 0, "memmove with overlap should work");
    return TEST_PASS;
}

static int test_memset_basic(void) {
    char arr[10];
    void *ret = memset(arr, 0xaa, 10);
    TEST_ASSERT_EQ((long long)ret, (long long)arr, "memset should return dst");
    for (int i = 0; i < 10; i++) {
        TEST_ASSERT_EQ((unsigned char)arr[i], 0xaa, "memset should fill with pattern");
    }
    return TEST_PASS;
}

static int test_memcmp_basic(void) {
    char a1[] = "abc", a2[] = "abc";
    TEST_ASSERT_EQ(memcmp(a1, a2, 3), 0, "memcmp equal strings");
    char b1[] = "abc", b2[] = "abd";
    TEST_ASSERT_LT(memcmp(b1, b2, 3), 0, "memcmp 'abc' < 'abd'");
    char c1[] = "abd", c2[] = "abc";
    TEST_ASSERT_GT(memcmp(c1, c2, 3), 0, "memcmp 'abd' > 'abc'");
    return TEST_PASS;
}

static int test_malloc_basic(void) {
    void *ptr = malloc(1024);
    TEST_ASSERT(ptr != NULL, "malloc should allocate");
    /* Write to it to ensure it's usable */
    volatile char *c = (volatile char *)ptr;
    *c = 'x';
    free(ptr);
    return TEST_PASS;
}

static int test_realloc_basic(void) {
    char *ptr = malloc(10);
    TEST_ASSERT(ptr != NULL, "malloc should allocate");
    ptr = realloc(ptr, 20);
    TEST_ASSERT(ptr != NULL, "realloc should resize");
    free(ptr);
    return TEST_PASS;
}

/* A block that gets smaller leaves its neighbour alone, whatever is left over. */
static int test_realloc_shrink(void) {
    for (size_t by = 0; by <= 96; by += 8) {
        char *first = malloc(112), *second = malloc(112), *smaller;

        TEST_ASSERT(first && second, "two blocks");
        memset(first, 1, 112);
        memset(second, 2, 112);
        smaller = realloc(first, 112 - by);
        TEST_ASSERT(smaller != NULL, "a smaller block");
        for (size_t i = 0; i < 112 - by; i++)
            TEST_ASSERT_EQ(smaller[i], 1, "its contents stay");
        for (size_t i = 0; i < 112; i++)
            TEST_ASSERT_EQ(second[i], 2, "so do those of the next one");
        free(smaller);
        free(second);           /* this looks at what is ahead of the block */
    }
    return TEST_PASS;
}

static void jump(jmp_buf env, int value) {
    longjmp(env, value);
}

static int test_environment(void) {
    char own[] = "FR_OWN=1";
    char **before = environ;
    char *given[] = { "FR_GIVEN=x", NULL };

    TEST_ASSERT_EQ(setenv("FR_A", "one", 1), 0, "a new variable");
    TEST_ASSERT_EQ(setenv("FR_A", "two", 0), 0, "one that is there stays");
    TEST_ASSERT_STR_EQ(getenv("FR_A"), "one", "its value");
    TEST_ASSERT_EQ(setenv("FR_A", "a longer value", 1), 0, "another value");
    TEST_ASSERT_STR_EQ(getenv("FR_A"), "a longer value", "its new value");
    TEST_ASSERT(getenv("FR_") == NULL, "only whole names count");
    TEST_ASSERT_EQ(putenv(own), 0, "a string of the caller");
    own[7] = '2';
    TEST_ASSERT_STR_EQ(getenv("FR_OWN"), "2", "is used itself");
    TEST_ASSERT_EQ(unsetenv("FR_A"), 0, "remove it");
    TEST_ASSERT(getenv("FR_A") == NULL && getenv("FR_OWN"), "and no other");
    TEST_ASSERT(setenv("A=B", "", 1) == -1 && errno == EINVAL, "a bad name");
    unsetenv("FR_OWN");

    environ = given;
    TEST_ASSERT_EQ(setenv("FR_B", "b", 1), 0, "with the array of somebody else");
    TEST_ASSERT(!strcmp(getenv("FR_GIVEN"), "x") && !strcmp(getenv("FR_B"), "b"), "both");
    TEST_ASSERT(given[1] == NULL, "which stays as it is");
    TEST_ASSERT(clearenv() == 0 && getenv("FR_B") == NULL, "nothing is left");
    environ = before;
    return TEST_PASS;
}

static int test_streams(void) {
    const char *path = "/tmp/stream";
    FILE *f = fopen(path, "w+");
    char line[32];
    int status, c;

    TEST_ASSERT(f != NULL, "open");
    fputs("first\nsecond\nthird\n", f);
    TEST_ASSERT_EQ(ftell(f), 19, "the position counts what is not written yet");
    TEST_ASSERT_EQ(fseek(f, 6, SEEK_SET), 0, "go back");
    TEST_ASSERT_STR_EQ(fgets(line, sizeof(line), f), "second\n", "and read from there");
    TEST_ASSERT_EQ(ftell(f), 13, "not what was read ahead");
    c = getc(f);
    ungetc(c, f);
    TEST_ASSERT_EQ(ftell(f), 13, "a byte that was given back");
    TEST_ASSERT_EQ(fseek(f, -6, SEEK_CUR), 0, "relative to what the caller has seen");
    TEST_ASSERT_EQ(getc(f), 'e', "the byte there");
    TEST_ASSERT_EQ(fseek(f, -2, SEEK_END), 0, "from the end");
    TEST_ASSERT_EQ(getc(f), 'd', "the last letter");
    TEST_ASSERT_EQ(fclose(f), 0, "close");

    /* exit() writes what is in the streams. */
    if (fork() == 0) {
        f = fopen(path, "a");
        fputs("more\n", f);
        exit(0);
    }
    wait(&status);
    f = fdopen(open(path, O_RDONLY), "r");
    TEST_ASSERT(f != NULL && fseek(f, 19, SEEK_SET) == 0, "a stream for a descriptor");
    TEST_ASSERT_STR_EQ(fgets(line, sizeof(line), f), "more\n", "what the child wrote");
    TEST_ASSERT(freopen("/dev/null", "r", f) == f && getc(f) == EOF, "another file");
    fclose(f);
    TEST_ASSERT_EQ(remove(path), 0, "remove");
    TEST_ASSERT(fopen(path, "rq") == NULL && errno == EINVAL, "a bad mode");
    TEST_ASSERT(fopen("/tmp", "w") == NULL, "a directory");

    if (access("/bin/sh", X_OK) < 0)
        return TEST_PASS;
    f = popen("echo from a command; exit 3", "r");
    TEST_ASSERT(f && fgets(line, sizeof(line), f), "read from a command");
    TEST_ASSERT_STR_EQ(line, "from a command\n", "what it printed");
    status = pclose(f);
    TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 3, "its status");
    status = system("exit 4");
    TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 4, "system() too");
    return TEST_PASS;
}

static int test_setjmp(void) {
    jmp_buf env;
    sigjmp_buf with_mask;
    sigset_t set, old;
    volatile int times = 0;
    int value = setjmp(env);

    TEST_ASSERT_EQ(value, times, "setjmp returns what longjmp says");
    times++;
    if (value < 3)
        jump(env, value + 1);
    if (setjmp(env) == 0)
        longjmp(env, 0);        /* which cannot be 0 */

    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    if (sigsetjmp(with_mask, 1) == 0) {
        sigprocmask(SIG_BLOCK, &set, NULL);
        siglongjmp(with_mask, 1);
    }
    sigprocmask(SIG_SETMASK, NULL, &old);
    TEST_ASSERT(!sigismember(&old, SIGUSR1), "the signal mask comes back");
    return TEST_PASS;
}

static int test_calloc_basic(void) {
    int *ptr = calloc(100, sizeof(int));
    TEST_ASSERT(ptr != NULL, "calloc should allocate");
    for (int i = 0; i < 100; i++) {
        TEST_ASSERT_EQ(ptr[i], 0, "calloc should zero-initialize");
    }
    free(ptr);
    return TEST_PASS;
}

/* ===== String utilities ===== */

static int test_strcat_basic(void) {
    char dst[20] = "hello ";
    const char *src = "world";
    char *ret = strcat(dst, src);
    TEST_ASSERT(ret == dst, "strcat should return dst");
    TEST_ASSERT_EQ(strcmp(dst, "hello world"), 0, "strcat should concatenate");
    return TEST_PASS;
}

static int test_strncat_basic(void) {
    char dst[20] = "hello ";
    const char *src = "world";
    char *ret = strncat(dst, src, 4);
    TEST_ASSERT(ret == dst, "strncat should return dst");
    TEST_ASSERT_EQ(strncmp(dst, "hello wor", 8), 0, "strncat should concatenate limited");
    return TEST_PASS;
}

/* ===== File operations ===== */

static int test_fread_basic(void) {
    /* read() cannot be exercised without a real file descriptor in
     * this test context; skip rather than claim it passed. */
    return TEST_SKIP;
}

static int test_fwrite_basic(void) {
    /* write() - can test with stdout */
    const char *msg = "test\n";
    ssize_t ret = write(STDOUT_FILENO, msg, 5);
    TEST_ASSERT_EQ(ret, 5, "write to stdout should succeed");
    return TEST_PASS;
}

static int test_fread_line_basic(void) {
    /* readline() cannot be exercised without a real file descriptor;
     * skip rather than claim it passed. */
    return TEST_SKIP;
}

static int test_fputs_basic(void) {
    const char *msg = "test";
    int ret = puts(msg);
    TEST_ASSERT(ret >= 0, "puts should return success");
    return TEST_PASS;
}

static int test_getchar_basic(void) {
    /* getchar() returns EOF when there is no input; that is not a
     * meaningful test of the function, so skip it. */
    return TEST_SKIP;
}

static int test_getline_basic(void) {
    /* getline() returns -1 on EOF when there is no input; that is not
     * a meaningful test of the function, so skip it. */
    return TEST_SKIP;
}

/* ===== Time functions ===== */

static int test_clock_basic(void) {
    struct timespec ts;
    long ret = clock_gettime(CLOCK_MONOTONIC, &ts);
    TEST_ASSERT(ret == 0, "clock_gettime should succeed");
    TEST_ASSERT(ts.tv_sec >= 0, "tv_sec should be non-negative");
    TEST_ASSERT(ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000, "tv_nsec should be valid");
    return TEST_PASS;
}

static int test_clock_realtime(void) {
    struct timespec ts;
    long ret = clock_gettime(CLOCK_REALTIME, &ts);

    TEST_ASSERT(ret == 0, "clock_gettime REALTIME should succeed");
    /* The kernel reads the CMOS RTC, which QEMU sets from the host clock.
     * A value before 2020 means it is still returning uptime. */
    TEST_ASSERT(ts.tv_sec > 1600000000L, "realtime should be a Unix timestamp");
    TEST_ASSERT(ts.tv_sec < 4102444800L, "realtime should be before 2100");
    TEST_ASSERT(ts.tv_nsec >= 0 && ts.tv_nsec < 1000000000L,
                "tv_nsec should be valid");
    return TEST_PASS;
}

static int test_clock_monotonic_precision(void) {
    struct timespec prev, ts;

    TEST_ASSERT(clock_gettime(CLOCK_MONOTONIC, &prev) == 0,
                "first MONOTONIC read should succeed");

    /* The PIT-only clock can only return multiples of 10 ms. The TSC
     * clocksource resolves below that; require evidence of it. */
    int subtick = (prev.tv_nsec % 10000000L) != 0;
    for (int i = 0; i < 100000 && !subtick; i++) {
        TEST_ASSERT(clock_gettime(CLOCK_MONOTONIC, &ts) == 0,
                    "MONOTONIC read should succeed");
        long long d = (long long)(ts.tv_sec - prev.tv_sec) * 1000000000LL +
                      (long long)(ts.tv_nsec - prev.tv_nsec);
        TEST_ASSERT(d >= 0, "MONOTONIC must not go backwards");
        if (ts.tv_nsec % 10000000L)
            subtick = 1;
        prev = ts;
    }
    TEST_ASSERT(subtick, "MONOTONIC should resolve below the 10 ms PIT tick");
    return TEST_PASS;
}

/* ===== Process operations ===== */

static int test_getpid_basic(void) {
    pid_t pid = getpid();
    TEST_ASSERT(pid > 0, "getpid should return positive PID");
    return TEST_PASS;
}

static int test_getppid_basic(void) {
    pid_t ppid = getppid();
    TEST_ASSERT(ppid >= 0, "getppid should return non-negative PPID");
    return TEST_PASS;
}

static int test_graphics_triangle(void) {
    struct gfx_canvas canvas;
    uint32_t bg, fg;

    if (gfx_open(&canvas) < 0) {
        if (errno == ENODEV)
            return TEST_SKIP;
        TEST_ASSERT(0, "gfx_open should succeed when a framebuffer is available");
    }
    TEST_ASSERT(canvas.width >= 32 && canvas.height >= 32,
                "framebuffer should be large enough to draw");
    bg = gfx_rgb(&canvas, 4, 8, 12);
    fg = gfx_rgb(&canvas, 240, 180, 40);
    gfx_clear(&canvas, bg);
    gfx_fill_triangle(&canvas, 4, 28, 28, 28, 16, 4, fg);
    gfx_line(&canvas, 4, 28, 28, 28, 5, fg);
    TEST_ASSERT_EQ(canvas.pixels[16 * canvas.width + 16], fg,
                   "filled triangle should color an interior pixel");
    TEST_ASSERT_EQ(canvas.pixels[0], bg, "clear should color the background");
    /* Claim the screen so gfx_present accepts the backbuffer. */
    TEST_ASSERT_EQ(gfx_claim_screen(), 0, "gfx_claim_screen should succeed");
    TEST_ASSERT_EQ(gfx_present(&canvas), 0, "present should accept the backbuffer");
    gfx_close(&canvas);
    gfx_claim_screen_release();
    return TEST_PASS;
}

static int test_exit_basic(void) {
    /* exit() cannot be tested directly - it would terminate the
     * process and the test harness with it. Skip rather than claim
     * it passed. */
    return TEST_SKIP;
}

static int test_abort_basic(void) {
    /* abort() cannot be tested directly - it would terminate the
     * process and the test harness with it. Skip rather than claim
     * it passed. */
    return TEST_SKIP;
}

/* ===== Test Suite Registration ===== */

static int test_libc_qol(void)
{
    int n = 0;
    char word[16];
    char *ap = NULL;
    char date[32];
    struct tm tm;
    time_t epoch = 0;
    char base[] = "a/b/c";
    char dir[] = "a/b/c";
    char *av[] = { "prog", "-x", "-n", "5", NULL };

    TEST_ASSERT(isdigit('7') && !isdigit('x'), "ctype digit classes");
    TEST_ASSERT(toupper('q') == 'Q' && tolower('Q') == 'q', "ctype case");

    TEST_ASSERT(sscanf("  -42 hello", "%d %15s", &n, word) == 2 &&
                n == -42 && strcmp(word, "hello") == 0, "sscanf");

    TEST_ASSERT(asprintf(&ap, "%s-%d", "x", 7) == 3 &&
                strcmp(ap, "x-7") == 0, "asprintf");
    free(ap);

    TEST_ASSERT(gmtime_r(&epoch, &tm) != NULL, "gmtime_r");
    TEST_ASSERT(strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &tm) == 19 &&
                strcmp(date, "1970-01-01 00:00:00") == 0, "strftime");

    TEST_ASSERT(strcmp(basename(base), "c") == 0, "basename");
    TEST_ASSERT(strcmp(dirname(dir), "a/b") == 0, "dirname");

    optind = 1;
    optreset = 1;
    TEST_ASSERT(getopt(4, av, "xn:") == 'x', "getopt short option");
    TEST_ASSERT(getopt(4, av, "xn:") == 'n' && strcmp(optarg, "5") == 0,
                "getopt argument");
    TEST_ASSERT(getopt(4, av, "xn:") == -1, "getopt end");
    return TEST_PASS;
}

struct test_suite test_init_system = {
    .name = "Userspace Tests",
    .cases = (struct test_case[]) {
        { "strlen_basic", test_strlen_basic, false },
        { "strnlen_basic", test_strnlen_basic, false },
        { "strcmp_basic", test_strcmp_basic, false },
        { "strncmp_basic", test_strncmp_basic, false },
        { "strcpy_basic", test_strcpy_basic, false },
        { "strncpy_basic", test_strncpy_basic, false },
        { "strdup_basic", test_strdup_basic, false },
        { "strchr_basic", test_strchr_basic, false },
        { "strstr_basic", test_strstr_basic, false },
        { "strchr_null", test_strchr_null, false },
        { "memcpy_basic", test_memcpy_basic, false },
        { "memmove_overlap_basic", test_memmove_overlap_basic, false },
        { "memset_basic", test_memset_basic, false },
        { "memcmp_basic", test_memcmp_basic, false },
        { "malloc_basic", test_malloc_basic, false },
        { "realloc_basic", test_realloc_basic, false },
        { "realloc_shrink", test_realloc_shrink, false },
        { "setjmp", test_setjmp, false },
        { "environment", test_environment, false },
        { "streams", test_streams, false },
        { "calloc_basic", test_calloc_basic, false },
        { "strcat_basic", test_strcat_basic, false },
        { "strncat_basic", test_strncat_basic, false },
        { "fread_basic", test_fread_basic, true },
        { "fwrite_basic", test_fwrite_basic, false },
        { "fread_line_basic", test_fread_line_basic, true },
        { "fputs_basic", test_fputs_basic, false },
        { "getchar_basic", test_getchar_basic, true },
        { "getline_basic", test_getline_basic, true },
        { "clock_basic", test_clock_basic, false },
        { "clock_realtime", test_clock_realtime, false },
        { "clock_monotonic_precision", test_clock_monotonic_precision, false },
        { "libc_qol", test_libc_qol, false },
        { "getpid_basic", test_getpid_basic, false },
        { "getppid_basic", test_getppid_basic, false },
        { "graphics_triangle", test_graphics_triangle, false },
        { "exit_basic", test_exit_basic, true },
        { "abort_basic", test_abort_basic, true },
    },
    .num_cases = 38,
};

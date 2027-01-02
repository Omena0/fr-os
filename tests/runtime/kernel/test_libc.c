/*
 * test_libc.c - what of the C library depends on the system it runs on. The rest is compared with
 * another library by `make libc-cases`.
 */

#include "test_framework.h"
#include <errno.h>
#include <grp.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>

#define FILE_NAME "/tmp/test_libc"

static int test_floats(void)
{
    char text[64];

    snprintf(text, sizeof(text), "%.3f %g %a %Lg", 2.0005, 1e100, 0.5, 1.5L);
    TEST_ASSERT_STR_EQ(text, "2.001 1e+100 0x1p-1 1.5", "floating-point numbers as text");
    TEST_ASSERT(strtod("0.1", NULL) == 0.1, "and back");
    TEST_ASSERT(sin(1) == 0x1.aed548f090ceep-1 && pow(2, 0.5) == sqrt(2), "sin(), pow() and sqrt()");
    return TEST_PASS;
}

static void *compute(void *result)
{
    double sum = 0;

    for (int i = 1; i <= 300000; i++)
        sum += sinl(i) / i;
    *(double *)result = sum;
    return NULL;
}

/* The x87 registers have to survive a switch to somebody else who uses them. */
static int test_floats_in_threads(void)
{
    double alone, sums[3];
    pthread_t threads[3];

    compute(&alone);
    for (int i = 0; i < 3; i++)
        TEST_ASSERT_EQ(pthread_create(&threads[i], NULL, compute, &sums[i]), 0, "a thread");
    for (int i = 0; i < 3; i++)
        pthread_join(threads[i], NULL);
    for (int i = 0; i < 3; i++)
        TEST_ASSERT(sums[i] == alone, "every thread gets the same result");
    return TEST_PASS;
}

static off_t size_of_file(void)
{
    struct stat st;

    return stat(FILE_NAME, &st) < 0 ? -1 : (off_t)st.st_size;
}

static int test_buffering(void)
{
    FILE *file = fopen(FILE_NAME, "w");

    TEST_ASSERT(file != NULL, "a file to write to");
    fputs("one\ntwo\n", file);
    TEST_ASSERT_EQ(size_of_file(), 0, "lines stay in the buffer of a file");
    fflush(file);
    TEST_ASSERT_EQ(size_of_file(), 8, "until it is flushed");
    setvbuf(file, NULL, _IONBF, 0);
    fputc('x', file);
    TEST_ASSERT_EQ(size_of_file(), 9, "there is none with _IONBF");
    fclose(file);
    file = fopen(FILE_NAME, "r+");
    TEST_ASSERT(fgetc(file) == 'o' && fseek(file, 0, SEEK_CUR) == 0 && fputc('N', file) == 'N',
                "reading and then writing");
    TEST_ASSERT(fseek(file, 0, SEEK_SET) == 0 && fgetc(file) == 'o' && fgetc(file) == 'N' &&
                    fgetc(file) == 'e', "the write is where the read ended");
    fclose(file);
    unlink(FILE_NAME);
    return TEST_PASS;
}

/* exit() writes what is in the buffers, and _exit() does not. */
static int test_exit_flushes(void)
{
    for (int flushes = 0; flushes < 2; flushes++) {
        pid_t child = fork();

        if (!child) {
            fputs("text", fopen(FILE_NAME, "w"));
            if (flushes)
                exit(0);
            _exit(0);
        }
        TEST_ASSERT(child > 0 && waitpid(child, NULL, 0) == child, "a child");
        TEST_ASSERT_EQ(size_of_file(), flushes ? 4 : 0, "what it has left in the file");
    }
    unlink(FILE_NAME);
    return TEST_PASS;
}

static int test_streams_on_pipes(void)
{
    FILE *from = popen("echo 12 3.5 word", "r");
    char word[10];
    double x;
    int n;

    TEST_ASSERT(from != NULL, "a program to read from");
    TEST_ASSERT_EQ(fscanf(from, "%d %lf %9s", &n, &x, word), 3, "three values");
    TEST_ASSERT(n == 12 && x == 3.5 && !strcmp(word, "word"), "are as written");
    TEST_ASSERT_EQ(pclose(from), 0, "it ends");
    return TEST_PASS;
}

static int test_wide_characters(void)
{
    wchar_t wide[8];
    char text[8];

    TEST_ASSERT(setlocale(LC_ALL, "") != NULL, "the locale of the user");
    TEST_ASSERT(setlocale(LC_ALL, "fi_FI.ISO-8859-1") == NULL, "one that does not exist");
    TEST_ASSERT_EQ(mbstowcs(wide, "a\u00e4\u20ac", 8), 3, "three characters");
    TEST_ASSERT(wide[2] == 0x20ac && wcstombs(text, wide, 8) == 6, "and back");
    TEST_ASSERT(wcwidth(L'a') == 1 && wcwidth(0x4e00) == 2 && wcwidth(0x301) == 0 &&
                    wcwidth('\n') == -1, "columns");
    return TEST_PASS;
}

#define WRITERS 4
#define LINES 2000

static void *write_lines(void *file)
{
    for (int i = 0; i < LINES; i++)
        fprintf(file, "%s %d\n", "a line that nobody else may come into", i % 10);
    return NULL;
}

static int test_streams_in_threads(void)
{
    FILE *file = fopen(FILE_NAME, "w+");
    pthread_t threads[WRITERS];
    char line[80];
    int count = 0;

    for (int i = 0; i < WRITERS; i++)
        TEST_ASSERT_EQ(pthread_create(&threads[i], NULL, write_lines, file), 0, "a thread");
    flockfile(file);
    fputs("two calls, ", file);
    usleep(20000);
    fputs("one line\n", file);
    funlockfile(file);
    for (int i = 0; i < WRITERS; i++)
        pthread_join(threads[i], NULL);
    rewind(file);
    while (fgets(line, sizeof(line), file)) {
        TEST_ASSERT(!strcmp(line, "two calls, one line\n") ||
                        (strlen(line) == 40 && !strncmp(line, "a line that nobody", 18)),
                    "every line is whole");
        count++;
    }
    TEST_ASSERT_EQ(count, WRITERS * LINES + 1, "and all are there");
    fclose(file);
    unlink(FILE_NAME);
    return TEST_PASS;
}

static int test_users(void)
{
    struct passwd user, *u;
    struct group group, *g;
    char text[1024];

    TEST_ASSERT(getpwnam_r("root", &user, text, sizeof(text), &u) == 0 && u == &user &&
                    user.pw_uid == 0 && text <= user.pw_dir && user.pw_dir < text + sizeof(text),
                "a user, with the strings in our memory");
    TEST_ASSERT(getpwnam_r("nobody at all", &user, text, sizeof(text), &u) == 0 && !u,
                "no such user is no error");
    TEST_ASSERT_EQ(getpwuid_r(0, &user, text, 5, &u), ERANGE, "too little memory");
    TEST_ASSERT(getgrgid_r(0, &group, text, sizeof(text), &g) == 0 && g == &group &&
                    !strcmp(group.gr_name, "root") && group.gr_mem, "a group");
    TEST_ASSERT_EQ(getgrnam_r("root", &group, text, 12, &g), ERANGE, "too little for its list");
    return TEST_PASS;
}

static int order(const void *a, const void *b, void *descending)
{
    int x = *(const int *)a, y = *(const int *)b;

    return *(bool *)descending ? y - x : x - y;
}

static int test_small_things(void)
{
    int numbers[] = { 3, 1, 2 };
    bool descending = true;
    double load[3];

    qsort_r(numbers, 3, sizeof(*numbers), order, &descending);
    TEST_ASSERT(numbers[0] == 3 && numbers[2] == 1, "qsort_r() passes the argument on");
    TEST_ASSERT_STR_EQ(strerror(EILSEQ), "Invalid or incomplete multibyte or wide character",
                       "an error with a text");
    TEST_ASSERT_STR_EQ(strerror(12345), "Unknown error 12345", "and one without");
    TEST_ASSERT_EQ(getloadavg(load, 3), 3, "the load of the system");
    TEST_ASSERT(*program_invocation_short_name && !strchr(program_invocation_short_name, '/'),
                "the name of this program");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "floats", test_floats, false },
    { "floats_in_threads", test_floats_in_threads, false },
    { "buffering", test_buffering, false },
    { "exit_flushes", test_exit_flushes, false },
    { "streams_on_pipes", test_streams_on_pipes, false },
    { "wide_characters", test_wide_characters, false },
    { "streams_in_threads", test_streams_in_threads, false },
    { "users", test_users, false },
    { "small_things", test_small_things, false },
};

struct test_suite test_libc = {
    .name = "C Library",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};

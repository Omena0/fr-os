/*
 * test_users.c - users, groups, and who may do what with a file.
 *
 * Each case runs in a child, which gives up its rights. Its exit status is the line of the
 * first thing that was wrong, or 0.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/fsuid.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ALICE   1001
#define BOB     1002
#define STAFF   50
#define DIR     "/tmp/users"

static int wrong_line;

#define CHECK(condition) do { if (!(condition)) { wrong_line = __LINE__; return; } } while (0)
#define FAILS(call, error) CHECK((errno = 0, (call) == -1) && errno == (error))

/* Returns the line that was wrong, or 0. The line is too large for an exit status. */
static int run_as_child(void (*body)(void))
{
    int fds[2], line = -1, status = 0;
    pid_t pid;

    if (pipe(fds) < 0)
        return -1;
    pid = fork();
    if (pid == 0) {
        umask(0);
        body();
        write(fds[1], &wrong_line, sizeof(wrong_line));
        _exit(0);
    }
    close(fds[1]);
    if (read(fds[0], &line, sizeof(line)) != sizeof(line))
        line = -1;
    close(fds[0]);
    waitpid(pid, &status, 0);
    return line;
}

static void become(uid_t uid, gid_t gid)
{
    if (setgroups(0, NULL) < 0 || setgid(gid) < 0 || setuid(uid) < 0)
        _exit(1);
}

static int make_file(const char *path, mode_t mode, uid_t uid, gid_t gid)
{
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0600);

    if (fd < 0 || write(fd, "text\n", 5) != 5 || fchown(fd, uid, gid) < 0 ||
        fchmod(fd, mode) < 0)
        return -1;
    return close(fd);
}

static mode_t mode_of(const char *path)
{
    struct stat st;

    return lstat(path, &st) < 0 ? 0 : st.st_mode & 07777;
}

static bool can(const char *path, int flags)
{
    int fd = open(path, flags);

    if (fd >= 0)
        close(fd);
    return fd >= 0;
}

/* ------------------------------------------------------------------ ids ------ */

static void ids(void)
{
    uid_t real, effective, saved;

    CHECK(getuid() == 0 && geteuid() == 0);
    FAILS(setuid((uid_t)-1), EINVAL);
    CHECK(seteuid(ALICE) == 0);             /* for now */
    CHECK(getuid() == 0 && geteuid() == ALICE);
    FAILS(setuid(BOB), EPERM);
    CHECK(seteuid(0) == 0);
    CHECK(setresuid(ALICE, BOB, 0) == 0);
    CHECK(getresuid(&real, &effective, &saved) == 0);
    CHECK(real == ALICE && effective == BOB && saved == 0);
    CHECK(setuid(0) == 0 && getuid() == ALICE);     /* privileged again... */
    CHECK(setuid(ALICE) == 0);                      /* ...and for good not */
    CHECK(getresuid(&real, &effective, &saved) == 0);
    CHECK(real == ALICE && effective == ALICE && saved == ALICE);
    FAILS(setuid(0), EPERM);
    FAILS(seteuid(0), EPERM);
    FAILS(setreuid(-1, 0), EPERM);
    FAILS(setgid(STAFF), EPERM);
    FAILS(setgroups(0, NULL), EPERM);
    CHECK(setresuid(-1, -1, -1) == 0);
}

static void for_files(void)
{
    struct stat st;
    int fd;

    unlink(DIR "-fsuid");
    fd = open(DIR "-fsuid", O_CREAT | O_RDWR, 0600);
    CHECK(fd >= 0 && close(fd) == 0);
    CHECK(setfsuid(ALICE) == 0 && setfsuid(-1) == ALICE);
    CHECK(geteuid() == 0);
    FAILS(open(DIR "-fsuid", O_RDONLY), EACCES);    /* root's */
    FAILS(chown(DIR "-fsuid", BOB, BOB), EPERM);
    CHECK(access(DIR "-fsuid", R_OK) == 0);         /* the real user may */
    CHECK(kill(1, 0) == 0);                         /* it still is root */
    CHECK(seteuid(0) == 0 && setfsuid(-1) == 0);    /* follows the effective one */
    CHECK(unlink(DIR "-fsuid") == 0);

    CHECK(setfsgid(STAFF) == 0 && setfsuid(ALICE) == 0);
    fd = open(DIR "-fsuid", O_CREAT | O_RDWR, 0640);
    CHECK(fd >= 0 && fstat(fd, &st) == 0 && st.st_uid == ALICE && st.st_gid == STAFF);
    CHECK(setgid(0) == 0 && setfsgid(-1) == 0 && setfsuid(-1) == ALICE);
    CHECK(unlink(DIR "-fsuid") == 0);

    CHECK(setresuid(ALICE, ALICE, BOB) == 0);
    CHECK(setfsuid(BOB) == ALICE && setfsuid(0) == BOB && setfsuid(-1) == BOB);
}

static void groups(void)
{
    gid_t list[NGROUPS_MAX + 1] = { STAFF, 7 }, got[NGROUPS_MAX];

    FAILS(setgroups(NGROUPS_MAX + 1, list), EINVAL);
    CHECK(setgroups(2, list) == 0);
    CHECK(getgroups(0, NULL) == 2);
    FAILS(getgroups(1, got), EINVAL);
    CHECK(getgroups(NGROUPS_MAX, got) == 2 && got[0] == STAFF && got[1] == 7);
    CHECK(setgid(3) == 0 && setuid(ALICE) == 0);
    CHECK(getgid() == 3 && getegid() == 3);
    if (fork() == 0)
        _exit(getuid() == ALICE && getgroups(0, NULL) == 2 ? 0 : 1);

    int status = -1;
    CHECK(wait(&status) > 0 && status == 0);
}

static void *set_in_thread(void *unused)
{
    (void)unused;
    become(ALICE, STAFF);
    return NULL;
}

/* The ids are those of the process. */
static void threads(void)
{
    pthread_t thread;

    CHECK(pthread_create(&thread, NULL, set_in_thread, NULL) == 0);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(getuid() == ALICE && geteuid() == ALICE && getgid() == STAFF);
}

/* ---------------------------------------------------------------- files ------ */

static void permissions(void)
{
    gid_t staff = STAFF;

    CHECK(make_file(DIR "/owner", 0604, ALICE, STAFF) == 0);
    CHECK(make_file(DIR "/group", 0060, ALICE, STAFF) == 0);
    CHECK(make_file(DIR "/other", 0006, ALICE, STAFF) == 0);
    CHECK(make_file(DIR "/nobody", 0000, 0, 0) == 0);
    CHECK(can(DIR "/nobody", O_RDWR));
    FAILS(access(DIR "/nobody", X_OK), EACCES);     /* not even root */

    CHECK(seteuid(ALICE) == 0);                     /* the owner */
    CHECK(can(DIR "/owner", O_RDWR));
    FAILS(open(DIR "/group", O_RDONLY), EACCES);
    FAILS(open(DIR "/other", O_RDONLY), EACCES);    /* the first that fits counts */
    FAILS(open(DIR "/nobody", O_RDONLY), EACCES);
    CHECK(access(DIR "/nobody", R_OK) == 0);        /* asks about the real user */
    FAILS(faccessat(AT_FDCWD, DIR "/nobody", R_OK, AT_EACCESS), EACCES);
    FAILS(eaccess(DIR "/nobody", W_OK), EACCES);

    CHECK(seteuid(0) == 0 && setgroups(1, &staff) == 0 && setgid(BOB) == 0);
    CHECK(seteuid(BOB) == 0);                       /* somebody in the group */
    CHECK(can(DIR "/group", O_RDWR));
    FAILS(open(DIR "/owner", O_RDONLY), EACCES);
    FAILS(open(DIR "/other", O_RDONLY), EACCES);

    CHECK(seteuid(0) == 0 && setgroups(0, NULL) == 0 && seteuid(BOB) == 0);
    CHECK(can(DIR "/other", O_RDWR));
    CHECK(can(DIR "/owner", O_RDONLY));
    FAILS(open(DIR "/owner", O_WRONLY), EACCES);
    FAILS(open(DIR "/owner", O_RDONLY | O_TRUNC), EACCES);
    FAILS(truncate(DIR "/owner", 0), EACCES);

    /* With no permissions, whoever makes a file still gets it. */
    int fd = open(DIR "/new", O_CREAT | O_RDWR, 0);
    CHECK(fd >= 0 && write(fd, "x", 1) == 1);
    FAILS(open(DIR "/new", O_RDONLY), EACCES);
}

static void directories(void)
{
    CHECK(mkdir(DIR "/closed", 0700) == 0 && mkdir(DIR "/closed/in", 0777) == 0);
    CHECK(make_file(DIR "/closed/file", 0666, 0, 0) == 0);
    CHECK(mkdir(DIR "/through", 0711) == 0);
    CHECK(make_file(DIR "/through/file", 0644, 0, 0) == 0);
    become(ALICE, ALICE);
    FAILS(open(DIR "/closed/file", O_RDONLY), EACCES);
    FAILS(chdir(DIR "/closed"), EACCES);
    FAILS(access(DIR "/closed/in", F_OK), EACCES);
    CHECK(can(DIR "/through/file", O_RDONLY));
    FAILS(open(DIR "/through", O_RDONLY | O_DIRECTORY), EACCES);
    FAILS(open(DIR "/through/new", O_CREAT | O_WRONLY, 0666), EACCES);
    FAILS(mkdir(DIR "/through/new", 0777), EACCES);
    FAILS(symlink("x", DIR "/through/new"), EACCES);
    FAILS(unlink(DIR "/through/file"), EACCES);
    FAILS(rename(DIR "/through/file", DIR "/file"), EACCES);
    FAILS(mkdir(DIR "/through/file", 0777), EEXIST);    /* this comes first */
    FAILS(unlink(DIR "/through/none"), ENOENT);
}

static void sticky(void)
{
    CHECK(mkdir(DIR "/sticky", 01777) == 0 && mode_of("/tmp") == 01777);
    CHECK(make_file(DIR "/sticky/hers", 0666, ALICE, ALICE) == 0);
    CHECK(make_file(DIR "/sticky/his", 0666, BOB, BOB) == 0);
    become(BOB, BOB);
    FAILS(unlink(DIR "/sticky/hers"), EPERM);
    FAILS(rename(DIR "/sticky/hers", DIR "/sticky/x"), EPERM);
    FAILS(rename(DIR "/sticky/his", DIR "/sticky/hers"), EPERM);
    CHECK(rename(DIR "/sticky/his", DIR "/sticky/x") == 0);
    CHECK(unlink(DIR "/sticky/x") == 0);
}

static void new_files(void)
{
    struct stat st;

    CHECK(mkdir(DIR "/shared", 02777) == 0 && chown(DIR "/shared", 0, STAFF) == 0);
    CHECK(mode_of(DIR "/shared") == 02777);
    CHECK(umask(027) == 0 && umask(027) == 027);
    become(ALICE, BOB);
    CHECK(mkdir(DIR "/dir", 0777) == 0 && mode_of(DIR "/dir") == 0750);
    CHECK(stat(DIR "/dir", &st) == 0 && st.st_uid == ALICE && st.st_gid == BOB);
    CHECK(close(open(DIR "/dir/file", O_CREAT | O_WRONLY, 0666)) == 0);
    CHECK(mode_of(DIR "/dir/file") == 0640);
    /* The group of the directory goes to everything in it. */
    CHECK(mkdir(DIR "/shared/dir", 0777) == 0 && mode_of(DIR "/shared/dir") == 02750);
    CHECK(close(open(DIR "/shared/dir/file", O_CREAT | O_WRONLY, 0666)) == 0);
    CHECK(stat(DIR "/shared/dir/file", &st) == 0 && st.st_uid == ALICE && st.st_gid == STAFF);
    CHECK(symlink("x", DIR "/link") == 0 && lstat(DIR "/link", &st) == 0);
    CHECK(st.st_uid == ALICE);
}

static void attributes(void)
{
    struct timespec past[2] = { { 1, 0 }, { 1, 0 } };
    gid_t staff = STAFF;
    struct stat st;

    CHECK(make_file(DIR "/mine", 0644, ALICE, ALICE) == 0);
    CHECK(make_file(DIR "/open", 0666, 0, 0) == 0);
    CHECK(symlink("open", DIR "/to-open") == 0);
    CHECK(lchown(DIR "/to-open", BOB, BOB) == 0 && stat(DIR "/to-open", &st) == 0);
    CHECK(st.st_uid == 0 && lstat(DIR "/to-open", &st) == 0 && st.st_uid == BOB);
    CHECK(setgroups(1, &staff) == 0 && setgid(ALICE) == 0 && setuid(ALICE) == 0);

    CHECK(chmod(DIR "/mine", 0600) == 0);
    FAILS(chmod(DIR "/open", 0600), EPERM);
    FAILS(chown(DIR "/mine", BOB, -1), EPERM);
    FAILS(chown(DIR "/mine", -1, BOB), EPERM);
    FAILS(chown(DIR "/open", -1, STAFF), EPERM);
    CHECK(chown(DIR "/mine", ALICE, STAFF) == 0);
    CHECK(chmod(DIR "/mine", 02755) == 0 && mode_of(DIR "/mine") == 02755);
    CHECK(fchmodat(AT_FDCWD, DIR "/mine", 0644, 0) == 0 && mode_of(DIR "/mine") == 0644);

    CHECK(utimensat(AT_FDCWD, DIR "/mine", past, 0) == 0);
    FAILS(utimensat(AT_FDCWD, DIR "/open", past, 0), EPERM);
    CHECK(utimensat(AT_FDCWD, DIR "/open", NULL, 0) == 0);  /* whoever can write */
    FAILS(utimensat(AT_FDCWD, "/bin/sh", NULL, 0), EACCES);

    FAILS(link("/bin/sh", DIR "/sh"), EXDEV);
    CHECK(link(DIR "/open", DIR "/open2") == 0);
}

static void foreign_link(void)
{
    CHECK(make_file(DIR "/secret", 0600, 0, 0) == 0);
    become(ALICE, ALICE);
    FAILS(link(DIR "/secret", DIR "/copy"), EPERM);
}

/* ------------------------------------------------------- set-user-ID bit ------ */

static bool copy(const char *from, const char *to)
{
    static char buf[65536];
    int in = open(from, O_RDONLY), out = open(to, O_CREAT | O_TRUNC | O_WRONLY, 0755);
    ssize_t n;

    while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof(buf))) > 0)
        if (write(out, buf, (size_t)n) != n)
            return false;
    return in >= 0 && out >= 0 && close(in) == 0 && close(out) == 0;
}

/* Whether this copy of cat can read what only root may. */
static bool cat_reads(void)
{
    int status = -1;
    pid_t pid = fork();

    if (pid == 0) {
        int null = open("/dev/null", O_WRONLY);

        dup2(null, 1);
        dup2(null, 2);
        execl(DIR "/cat", "cat", DIR "/secret", NULL);
        _exit(126);
    }
    return waitpid(pid, &status, 0) == pid && status == 0;
}

static void set_user_id(void)
{
    CHECK(make_file(DIR "/secret", 0600, 0, 0) == 0 && copy("/bin/cat", DIR "/cat"));
    CHECK(setgroups(0, NULL) == 0 && setgid(ALICE) == 0);
    CHECK(seteuid(ALICE) == 0 && !can(DIR "/secret", O_RDONLY) && seteuid(0) == 0);

    CHECK(setresuid(ALICE, ALICE, 0) == 0 && !cat_reads());
    CHECK(seteuid(0) == 0 && chmod(DIR "/cat", 04755) == 0 && seteuid(ALICE) == 0);
    CHECK(cat_reads());
    /* A new owner does not get what the old one has allowed. */
    CHECK(seteuid(0) == 0 && chown(DIR "/cat", 0, STAFF) == 0);
    CHECK(mode_of(DIR "/cat") == 0755);

    CHECK(chmod(DIR "/cat", 04755) == 0 && seteuid(ALICE) == 0);
    CHECK(prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) == 0 && !cat_reads());
}

static void nosuid(void)
{
    bool reads;

    CHECK(make_file(DIR "/secret", 0600, 0, 0) == 0 && copy("/bin/cat", DIR "/cat"));
    CHECK(chmod(DIR "/cat", 04755) == 0);
    CHECK(mount(DIR, DIR, NULL, MS_BIND, NULL) == 0);
    CHECK(mount(NULL, DIR, NULL, MS_REMOUNT | MS_BIND | MS_NOSUID, NULL) == 0);
    CHECK(setresuid(ALICE, ALICE, 0) == 0);
    reads = cat_reads();
    CHECK(seteuid(0) == 0 && umount(DIR) == 0 && !reads);
}

/* Whoever can write to such a program could otherwise make it do anything. */
static void written_program(void)
{
    int fd;

    CHECK(make_file(DIR "/program", 06777, 0, 0) == 0);
    CHECK(mode_of(DIR "/program") == 06777);
    become(ALICE, ALICE);
    fd = open(DIR "/program", O_WRONLY);
    CHECK(fd >= 0 && write(fd, "x", 1) == 1);
    CHECK(mode_of(DIR "/program") == 0777);
}

static void execution(void)
{
    char *argv[] = { "x", NULL };

    CHECK(make_file(DIR "/program", 0644, 0, 0) == 0);
    FAILS(execve(DIR "/program", argv, argv), EACCES);
    CHECK(copy("/bin/true", DIR "/hidden") && chmod(DIR "/hidden", 0711) == 0);
    become(ALICE, ALICE);
    FAILS(open(DIR "/hidden", O_RDONLY), EACCES);
    execve(DIR "/hidden", argv, argv + 1);      /* needs no reading. */
    CHECK(false);
}

static void auxiliary(void)
{
    CHECK(getauxval(AT_UID) == 0 && getauxval(AT_EUID) == 0 && getauxval(AT_SECURE) == 0);
}

/* ------------------------------------------------------ other processes ------ */

static pid_t sleeper(uid_t uid)
{
    int ready[2];
    char c;
    pid_t pid;

    pipe(ready);
    pid = fork();
    if (pid == 0) {
        become(uid, uid);
        write(ready[1], "x", 1);
        for (;;)
            pause();
    }
    read(ready[0], &c, 1);
    close(ready[0]);
    close(ready[1]);
    return pid;
}

static void signals(void)
{
    pid_t hers = sleeper(ALICE), his = sleeper(BOB);
    int status;

    CHECK(setresuid(ALICE, ALICE, 0) == 0);
    FAILS(kill(his, SIGTERM), EPERM);
    FAILS(kill(his, 0), EPERM);
    CHECK(kill(his, SIGCONT) == 0);             /* in the same session */
    CHECK(kill(hers, SIGTERM) == 0);
    CHECK(waitpid(hers, &status, 0) == hers && WIFSIGNALED(status));
    CHECK(seteuid(0) == 0 && kill(his, SIGKILL) == 0);
    CHECK(waitpid(his, &status, 0) == his);
}

static void proc_files(void)
{
    pid_t his = sleeper(BOB);
    char path[64], text[1024] = "", link[16];
    struct stat st;
    int fd;

    snprintf(path, sizeof(path), "/proc/%d/status", his);
    CHECK(stat(path, &st) == 0 && st.st_uid == BOB);
    CHECK(setresuid(ALICE, ALICE, 0) == 0);
    fd = open(path, O_RDONLY);
    CHECK(fd >= 0 && read(fd, text, sizeof(text) - 1) > 0);
    CHECK(strstr(text, "Uid:\t1002\t1002\t1002\t1002\n") != NULL);
    snprintf(path, sizeof(path), "/proc/%d/environ", his);
    FAILS(open(path, O_RDONLY), EACCES);
    snprintf(path, sizeof(path), "/proc/%d/fd/0", his);
    FAILS(readlink(path, link, sizeof(link)), EACCES);
    snprintf(path, sizeof(path), "/proc/%d/exe", his);
    FAILS(readlink(path, link, sizeof(link)), EACCES);
    FAILS(open(path, O_RDONLY), EACCES);
    CHECK(can("/proc/self/maps", O_RDONLY) && seteuid(0) == 0);
    CHECK(kill(his, SIGKILL) == 0);
}

static void privileged_calls(void)
{
    become(ALICE, ALICE);
    FAILS(mount("none", "/tmp", "ramfs", 0, NULL), EPERM);
    FAILS(umount("/tmp"), EPERM);
    FAILS(open("/dev/console", O_RDONLY), EACCES);
    CHECK(can("/dev/null", O_RDWR));
    CHECK(getsid(0) == getsid(getpid()) && getsid(0) > 0);
    FAILS(getsid(0x7ffffff), ESRCH);
}

/* --------------------------------------------------------------- the list ---- */

static void remove_all(void)
{
    char *argv[] = { "sh", "-c", "rm -rf " DIR, NULL };
    pid_t pid = fork();

    if (pid == 0) {
        execv("/bin/sh", argv);
        _exit(1);
    }
    waitpid(pid, NULL, 0);
}

static int run_case(void (*body)(void))
{
    int line;

    TEST_ASSERT_EQ(mkdir(DIR, 0777), 0, "a directory to work in");
    chmod(DIR, 0777);
    line = run_as_child(body);
    remove_all();
    TEST_ASSERT_EQ(line, 0, "the line that is wrong");
    return TEST_PASS;
}

#define CASE(name) static int test_##name(void) { return run_case(name); }
CASE(ids)
CASE(for_files)
CASE(groups)
CASE(threads)
CASE(permissions)
CASE(directories)
CASE(sticky)
CASE(new_files)
CASE(attributes)
CASE(foreign_link)
CASE(set_user_id)
CASE(nosuid)
CASE(written_program)
CASE(auxiliary)
CASE(signals)
CASE(proc_files)
CASE(privileged_calls)

/* This one ends by running another program, so its status is that of /bin/true. */
static int test_execution(void)
{
    int status = -1;
    pid_t pid;

    TEST_ASSERT_EQ(mkdir(DIR, 0777), 0, "a directory to work in");
    pid = fork();
    if (pid == 0) {
        execution();
        _exit(1);
    }
    waitpid(pid, &status, 0);
    remove_all();
    TEST_ASSERT_EQ(status, 0, "a program that can be run and not read");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "users_ids", test_ids, false },
    { "users_for_files", test_for_files, false },
    { "users_groups", test_groups, false },
    { "users_threads", test_threads, false },
    { "users_permissions", test_permissions, false },
    { "users_directories", test_directories, false },
    { "users_sticky", test_sticky, false },
    { "users_new_files", test_new_files, false },
    { "users_attributes", test_attributes, false },
    { "users_foreign_link", test_foreign_link, false },
    { "users_set_user_id", test_set_user_id, false },
    { "users_nosuid", test_nosuid, false },
    { "users_written_program", test_written_program, false },
    { "users_auxiliary", test_auxiliary, false },
    { "users_execution", test_execution, false },
    { "users_signals", test_signals, false },
    { "users_proc_files", test_proc_files, false },
    { "users_privileged_calls", test_privileged_calls, false },
};

struct test_suite test_users = {
    .name = "Users",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};

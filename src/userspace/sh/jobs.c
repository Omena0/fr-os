/*
 * jobs.c - the processes of the shell.
 *
 * A job is a pipeline. With job control, it is a process group of its own. The terminal has one
 * group in the foreground, which gets ^C and ^Z: the shell puts a job there while it waits for
 * it, and takes the terminal back afterwards. Without job control, as in a script, everything
 * stays in the group of the shell.
 *
 * What the shell runs for itself, such as a $( ), is a job without a text. It never has a group,
 * and nobody hears of it.
 */
#include <errno.h>
#include <fcntl.h>
#include <kbd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include "sh.h"

enum state { RUNNING, STOPPED, DONE };

struct process {
    pid_t pid;
    enum state state;
    int status;                 /* as waitpid() gives it */
};

struct job {
    struct job *next;
    unsigned number;
    unsigned used;              /* a higher one was in the foreground or stopped later */
    char *text;
    pid_t group;                /* or 0 */
    struct process *processes;
    size_t count;
    bool background;
    enum state reported;        /* what the user knows about it */
    bool has_modes;
    struct termios modes;       /* of the terminal, while it is stopped */
};

static struct job *jobs;
static unsigned uses;
static int terminal = -1;
static pid_t shell_group;
static struct termios shell_modes;

/* ------------------------------------------------------------ the list ----- */

struct job *job_create(const char *text, bool background)
{
    struct job *j = xmalloc(sizeof(*j)), **end = &jobs;
    unsigned number = 0;

    for (; *end; end = &(*end)->next)
        if ((*end)->number > number)
            number = (*end)->number;
    *j = (struct job){ .number = text ? number + 1 : 0, .used = ++uses,
                       .text = text ? xstrdup(text) : NULL, .background = background };
    *end = j;
    return j;
}

static void job_free(struct job *j)
{
    struct job **at = &jobs;

    while (*at != j)
        at = &(*at)->next;
    *at = j->next;
    free(j->text);
    free(j->processes);
    free(j);
}

static enum state job_state(const struct job *j)
{
    enum state state = DONE;

    for (size_t i = 0; i < j->count; i++) {
        if (j->processes[i].state == RUNNING)
            return RUNNING;
        if (j->processes[i].state == STOPPED)
            state = STOPPED;
    }
    return state;
}

static int exit_status(int status)
{
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status)
         : WIFSTOPPED(status) ? 128 + WSTOPSIG(status) : WEXITSTATUS(status);
}

static int job_status(const struct job *j)
{
    int status = j->count ? exit_status(j->processes[j->count - 1].status) : 127;

    for (size_t i = j->count; shell.pipe_fail && !status && i-- > 0;)
        status = exit_status(j->processes[i].status);
    return status;
}

static void update(pid_t pid, int status)
{
    for (struct job *j = jobs; j; j = j->next) {
        for (size_t i = 0; i < j->count; i++) {
            struct process *p = &j->processes[i];

            if (p->pid != pid || p->state == DONE)
                continue;
            if (WIFCONTINUED(status)) {
                p->state = RUNNING;
                j->reported = RUNNING;
                return;
            }
            p->state = WIFSTOPPED(status) ? STOPPED : DONE;
            p->status = status;
            return;
        }
    }
}

/* Learn about one child, and wait for that if asked to. Returns whether there was one. */
static bool collect(bool wait)
{
    int status;
    pid_t pid = waitpid(-1, &status, WUNTRACED | WCONTINUED | (wait ? 0 : WNOHANG));

    if (pid > 0)
        update(pid, status);
    return pid > 0;
}

/* ------------------------------------------------------------ messages ----- */

static void print_job(const struct job *j, bool with_group)
{
    const struct job *newest = NULL;
    char state[48] = "Running";
    int last = j->count ? j->processes[j->count - 1].status : 0;

    for (const struct job *other = jobs; other; other = other->next)
        if (other->number && (!newest || other->used > newest->used))
            newest = other;
    if (job_state(j) == STOPPED)
        strcpy(state, "Stopped");
    else if (job_state(j) == DONE && WIFSIGNALED(last))
        snprintf(state, sizeof(state), "%s", strsignal(WTERMSIG(last)));
    else if (job_state(j) == DONE && WEXITSTATUS(last))
        snprintf(state, sizeof(state), "Exit %d", WEXITSTATUS(last));
    else if (job_state(j) == DONE)
        strcpy(state, "Done");
    printf("[%u]%c ", j->number, j == newest ? '+' : ' ');
    if (with_group)
        printf("%d ", (int)j->processes[0].pid);
    printf("%-10s %s\n", state, j->text);
}

void jobs_notify(void)
{
    while (collect(false))
        ;
    for (struct job *j = jobs, *next; j; j = next) {
        enum state state = job_state(j);

        next = j->next;
        if (!j->number || state == RUNNING)
            continue;
        if (shell.interactive && state != j->reported)
            print_job(j, false);
        j->reported = state;
        /* A script can still ask for the status with `wait`. */
        if (state == DONE && shell.interactive)
            job_free(j);
    }
    fflush(stdout);
}

/* ------------------------------------------------------------ terminal ----- */

void jobs_init(void)
{
    if (!shell.interactive)
        return;
    terminal = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);
    if (terminal < 0 || tcgetattr(terminal, &shell_modes) < 0)
        return;
    shell_group = getpgrp();
    if (shell_group != getpid() && setpgid(0, 0) == 0)
        shell_group = getpid();
    if (tcsetpgrp(terminal, shell_group) < 0)
        complain("no job control here: %s", strerror(errno));
    else
        shell.monitor = true;
}

/* The jobs belong to the shell that this process was. */
void jobs_leave(void)
{
    while (jobs)
        job_free(jobs);
    shell.monitor = false;
    shell.interactive = false;
}

/* Take the terminal back, and undo what the job may have done to it. */
static void reclaim_terminal(struct job *j)
{
    int last = j->count ? j->processes[j->count - 1].status : 0;
    int flags = fcntl(terminal, F_GETFL);

    tcsetpgrp(terminal, shell_group);
    if (job_state(j) == STOPPED)
        j->has_modes = tcgetattr(terminal, &j->modes) == 0;
    /* A program that ends by itself may have changed them on purpose. */
    if (job_state(j) == DONE && WIFEXITED(last) && !WEXITSTATUS(last))
        tcgetattr(terminal, &shell_modes);
    else
        tcsetattr(terminal, TCSADRAIN, &shell_modes);
    if (flags >= 0 && flags & O_NONBLOCK)
        fcntl(terminal, F_SETFL, flags & ~O_NONBLOCK);
    kbd_typematic(KBD_TYPEMATIC_DEFAULT);
}

/* ------------------------------------------------------ running things ----- */

pid_t job_fork(struct job *j)
{
    bool group = shell.monitor && j->text;
    pid_t pid;

    /* What is in there would come out twice. */
    fflush(stdout);
    pid = fork();
    if (pid < 0) {
        complain("cannot start a process: %s", strerror(errno));
        return pid;
    }
    /* Parent and child both do this, so it is done before either of them goes on. */
    if (group) {
        pid_t leader = j->group ? j->group : pid ? pid : getpid();

        setpgid(pid, leader);
        if (!j->background)
            tcsetpgrp(terminal, leader);
        j->group = leader;
    }
    if (pid) {
        j->processes = xrealloc(j->processes, (j->count + 1) * sizeof(*j->processes));
        j->processes[j->count++] = (struct process){ .pid = pid };
        return pid;
    }
    traps_reset();
    if (j->background && !group) {
        int null = open("/dev/null", O_RDONLY);

        signal(SIGINT, SIG_IGN);
        signal(SIGQUIT, SIG_IGN);
        if (null > 0) {
            dup2(null, STDIN_FILENO);
            close(null);
        }
    }
    jobs_leave();
    return 0;
}

int job_wait(struct job *j)
{
    bool group = shell.monitor && j->text;
    int status;

    while (job_state(j) == RUNNING) {
        if (!collect(true) && errno != EINTR)
            break;
    }
    if (group)
        reclaim_terminal(j);
    status = job_status(j);
    if (job_state(j) == STOPPED) {
        j->background = true;
        j->used = ++uses;
        j->reported = STOPPED;
        putchar('\n');
        print_job(j, false);
        fflush(stdout);
        return status;
    }
    if (j->count && j->text && WIFSIGNALED(j->processes[j->count - 1].status)) {
        int signal = WTERMSIG(j->processes[j->count - 1].status);

        if (signal == SIGINT) {
            /* The user wants the whole command to end, not only this part. */
            if (group) {
                fputc('\n', stderr);
                shell.unwind = UNWIND_ABORT;
            }
        } else if (signal != SIGPIPE) {
            fprintf(stderr, "%s: %s\n", j->text, strsignal(signal));
        }
    }
    job_free(j);
    return status;
}

void job_detach(struct job *j)
{
    if (!j->count) {
        job_free(j);
        return;
    }
    shell.last_background = j->processes[j->count - 1].pid;
    if (shell.interactive)
        fprintf(stderr, "[%u] %d\n", j->number, (int)shell.last_background);
}

/* ------------------------------------------------------------ builtins ----- */

/* The job for a %1, %+, %-, %name, or for NULL. */
static struct job *pick(const char *command, const char *which)
{
    struct job *best = NULL, *second = NULL;

    for (struct job *j = jobs; j; j = j->next) {
        if (!j->number)
            continue;
        if (!best || j->used > best->used) {
            second = best;
            best = j;
        } else if (!second || j->used > second->used) {
            second = j;
        }
    }
    if (which && !strcmp(which, "%-"))
        best = second ? second : best;
    else if (which && strcmp(which, "%%") && strcmp(which, "%+")) {
        const char *name = which + (*which == '%');
        char *end;
        unsigned long number = strtoul(name, &end, 10);

        best = NULL;
        for (struct job *j = jobs; j && !best; j = j->next)
            if (j->number && (*end ? !strncmp(j->text, name, strlen(name)) : j->number == number))
                best = j;
    }
    if (!best)
        complain("%s: %s: no such job", command, which ? which : "current");
    return best;
}

int builtin_jobs(int argc, char **argv)
{
    bool with_group = argc > 1 && !strcmp(argv[1], "-l");
    bool only_group = argc > 1 && !strcmp(argv[1], "-p");

    while (collect(false))
        ;
    for (struct job *j = jobs, *next; j; j = next) {
        next = j->next;
        if (!j->number)
            continue;
        if (only_group)
            printf("%d\n", (int)j->processes[0].pid);
        else
            print_job(j, with_group);
        j->reported = job_state(j);
        if (j->reported == DONE && shell.interactive)
            job_free(j);
    }
    return 0;
}

static void resume(struct job *j)
{
    for (size_t i = 0; i < j->count; i++)
        if (j->processes[i].state == STOPPED)
            j->processes[i].state = RUNNING;
    j->reported = RUNNING;
    j->used = ++uses;
    kill(-j->group, SIGCONT);
}

int builtin_fg(int argc, char **argv)
{
    struct job *j = shell.monitor ? pick("fg", argc > 1 ? argv[1] : NULL) : NULL;

    if (!shell.monitor)
        complain("fg: there is no job control");
    if (!j)
        return 1;
    puts(j->text);
    fflush(stdout);
    j->background = false;
    tcsetpgrp(terminal, j->group);
    if (j->has_modes)
        tcsetattr(terminal, TCSADRAIN, &j->modes);
    resume(j);
    return job_wait(j);
}

int builtin_bg(int argc, char **argv)
{
    struct job *j = shell.monitor ? pick("bg", argc > 1 ? argv[1] : NULL) : NULL;

    if (!shell.monitor)
        complain("bg: there is no job control");
    if (!j)
        return 1;
    j->background = true;
    resume(j);
    print_job(j, false);
    return 0;
}

/* Returns the status, or 130 if the user does not want to wait any more. */
static int wait_for(struct job *j)
{
    int status;

    while (job_state(j) == RUNNING) {
        if (!collect(true) && errno != EINTR)
            break;
        traps_run();
        if (interrupted())
            return 130;
    }
    status = job_status(j);
    if (job_state(j) == DONE)
        job_free(j);
    return status;
}

int builtin_wait(int argc, char **argv)
{
    int status = 0;

    if (argc < 2) {
        struct job *j = jobs;

        while (j && !interrupted()) {
            struct job *next = j->next;

            if (j->number && job_state(j) != STOPPED)
                wait_for(j);
            j = next;
        }
        return interrupted() ? 130 : 0;
    }
    for (int i = 1; i < argc && !interrupted(); i++) {
        struct job *found = NULL;

        if (*argv[i] == '%') {
            found = pick("wait", argv[i]);
        } else {
            pid_t pid = atoi(argv[i]);

            for (struct job *j = jobs; j; j = j->next)
                for (size_t n = 0; n < j->count; n++)
                    if (j->processes[n].pid == pid)
                        found = j;
            if (!found)
                complain("wait: %s: this is no child of the shell", argv[i]);
        }
        status = found ? wait_for(found) : 127;
    }
    return status;
}

static int list_signals(int argc, char **argv)
{
    if (argc > 2) {
        for (int i = 2; i < argc; i++) {
            int number = atoi(argv[i]);
            const char *name = signal_name(number > 128 ? number - 128 : number);

            if (number)
                puts(name ? name : argv[i]);
            else
                printf("%d\n", signal_number(argv[i]));
        }
        return 0;
    }
    for (int i = 1; signal_name(i); i++)
        printf("%2d %-8s%s", i, signal_name(i), i % 6 && signal_name(i + 1) ? " " : "\n");
    return 0;
}

int builtin_kill(int argc, char **argv)
{
    int signal = SIGTERM, first = 1, result = 0;

    if (argc > 1 && !strcmp(argv[1], "-l"))
        return list_signals(argc, argv);
    if (argc > 2 && !strcmp(argv[1], "-s")) {
        signal = signal_number(argv[2]);
        first = 3;
    } else if (argc > 1 && argv[1][0] == '-' && argv[1][1] && strcmp(argv[1], "--")) {
        signal = signal_number(argv[1] + 1);
        first = 2;
    }
    first += first < argc && !strcmp(argv[first], "--");
    if (signal < 0) {
        complain("kill: no such signal");
        return 2;
    }
    if (first >= argc) {
        complain("kill: usage: kill [-SIGNAL] PID or %%JOB ...");
        return 2;
    }
    for (int i = first; i < argc; i++) {
        struct job *j = *argv[i] == '%' ? pick("kill", argv[i]) : NULL;
        char *end;
        pid_t pid = j ? (j->group ? -j->group : j->processes[0].pid)
                      : (pid_t)strtol(argv[i], &end, 10);

        if (*argv[i] == '%' ? !j : *end || end == argv[i]) {
            if (*argv[i] != '%')
                complain("kill: %s: this is no process", argv[i]);
            result = 1;
        } else if (kill(pid, signal) < 0) {
            complain("kill: %s: %s", argv[i], strerror(errno));
            result = 1;
        } else if (j && job_state(j) == STOPPED && signal != SIGCONT && signal != SIGSTOP) {
            kill(pid, SIGCONT);         /* it cannot end before it runs */
        }
    }
    return result;
}

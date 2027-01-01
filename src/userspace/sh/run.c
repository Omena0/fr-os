/*
 * run.c - walking over the tree of a command.
 *
 * Whatever leaves several commands at once, such as `break`, `return` or an error, sets
 * shell.unwind. Everything that runs more than one command looks at it in between.
 */
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sh.h"

#define FIRST_OWN_FD    10      /* from here on, the shell keeps what a program must not see */
#define MAX_CALLS       500     /* of functions in functions */

static struct function *function_list;
static int captured = -1;       /* the status of the last $( ) */

/* -------------------------------------------------------- redirection ------ */

struct undo {
    struct undo *next;
    int fd;                     /* -1: a redirect() began here */
    int saved;                  /* -1: it was closed */
};

static struct undo *undos;

static void undo_add(int fd, int saved)
{
    struct undo *u = xmalloc(sizeof(*u));

    *u = (struct undo){ .next = undos, .fd = fd, .saved = saved };
    undos = u;
}

void redirect_undo(void)
{
    bool last = false;

    fflush(stdout);
    while (!last) {
        struct undo *u = undos;

        undos = u->next;
        last = u->fd < 0;
        if (!last && u->saved < 0) {
            close(u->fd);
        } else if (!last) {
            dup2(u->saved, u->fd);
            close(u->saved);
        }
        free(u);
    }
}

/* Make `from` also `to`. */
static bool copy_fd(int from, int to, bool keep)
{
    if (!keep)
        undo_add(to, fcntl(to, F_DUPFD_CLOEXEC, FIRST_OWN_FD));
    return from == to || dup2(from, to) >= 0;
}

/* A file with this text that can be read from its start. */
static int open_text(const char *text)
{
    size_t length = strlen(text);
    char path[64];
    int ends[2], fd;

    if (length <= PIPE_BUF) {   /* so much always fits into a pipe */
        if (pipe2(ends, O_CLOEXEC) < 0)
            return -1;
        if (length && write(ends[1], text, length) != (ssize_t)length)
            complain("cannot write a here-document");
        close(ends[1]);
        return ends[0];
    }
    snprintf(path, sizeof(path), "/tmp/sh-%d", (int)getpid());
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    while (length) {
        ssize_t n = write(fd, text, length);

        if (n <= 0)
            break;
        text += n;
        length -= (size_t)n;
    }
    close(fd);
    fd = length ? -1 : open(path, O_RDONLY | O_CLOEXEC);
    unlink(path);
    return fd;
}

static int open_target(const struct redirect *r, const char *target)
{
    int write_flags = O_WRONLY | O_CREAT | O_CLOEXEC;
    struct stat st;

    switch (r->type) {
    case REDIRECT_IN:
        return open(target, O_RDONLY | O_CLOEXEC);
    case REDIRECT_BOTH:
        return open(target, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    case REDIRECT_APPEND: case REDIRECT_APPEND_ERR:
        return open(target, write_flags | O_APPEND, 0666);
    case REDIRECT_HERE: case REDIRECT_HERE_STRING:
        return open_text(target);
    case REDIRECT_OUT: case REDIRECT_OUT_ERR:
        if (shell.no_clobber && stat(target, &st) == 0 && S_ISREG(st.st_mode)) {
            errno = EEXIST;
            return -1;
        }
        break;
    default:
        break;
    }
    return open(target, write_flags | O_TRUNC, 0666);
}

static char *redirect_target(const struct redirect *r)
{
    char *target;

    if (r->type == REDIRECT_HERE)
        return r->literal ? xstrdup(r->target) : expand_text(r->target);
    target = expand_string(r->target);
    if (r->type == REDIRECT_HERE_STRING) {
        struct text text = { 0 };

        text_add_string(&text, target);
        text_add_char(&text, '\n');
        free(target);
        target = text_take(&text);
    }
    return target;
}

static bool redirect_one(const struct redirect *r, bool keep)
{
    char *target = redirect_target(r), *end;
    bool errors = r->type == REDIRECT_OUT_ERR || r->type == REDIRECT_APPEND_ERR, done;
    int fd;

    if (r->type == REDIRECT_COPY) {
        long number = strtol(target, &end, 10);

        if (!strcmp(target, "-")) {
            if (!keep)
                undo_add(r->fd, fcntl(r->fd, F_DUPFD_CLOEXEC, FIRST_OWN_FD));
            close(r->fd);
            free(target);
            return true;
        }
        if (*target && !*end) {
            done = fcntl((int)number, F_GETFD) >= 0 && copy_fd((int)number, r->fd, keep);
            if (!done)
                complain("%s: %s", target, strerror(EBADF));
            free(target);
            return done;
        }
        errors = r->fd == 1;    /* >&file is the same as &>file */
    }
    fd = shell.unwind ? -1 : open_target(r, target);
    if (fd < 0) {
        if (!shell.unwind)
            complain("%s: %s", target, strerror(errno));
        free(target);
        return false;
    }
    free(target);
    done = copy_fd(fd, r->fd, keep) && (!errors || copy_fd(fd, 2, keep));
    if (fd != r->fd)
        close(fd);
    else
        fcntl(fd, F_SETFD, 0);
    return done;
}

/* Unless `keep` is set, redirect_undo() has to follow, but not after a failure. */
bool redirect(const struct redirect *r, bool keep)
{
    fflush(stdout);
    if (!keep)
        undo_add(-1, -1);
    for (; r; r = r->next) {
        if (redirect_one(r, keep))
            continue;
        if (!keep)
            redirect_undo();
        return false;
    }
    return true;
}

/* ----------------------------------------------------------- programs ------ */

static bool is_program(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

char *find_program(const char *name)
{
    const char *path = var_get("PATH");

    if (strchr(name, '/'))
        return is_program(name) ? xstrdup(name) : NULL;
    while (path && *name) {
        size_t length = strcspn(path, ":");
        struct text full = { 0 };

        text_add(&full, path, length);
        text_add_string(&full, length ? "/" : "./");
        text_add_string(&full, name);
        if (is_program(full.s))
            return text_take(&full);
        text_free(&full);
        path = path[length] ? path + length + 1 : NULL;
    }
    return NULL;
}

void run_program(char **argv)
{
    bool has_path = strchr(argv[0], '/') != NULL;
    char *path = has_path ? xstrdup(argv[0]) : find_program(argv[0]);
    struct stat st;
    int status = 127;

    fflush(stdout);
    if (!path) {
        /* Without a root filesystem, the kernel still has a few programs of its own. */
        execve(argv[0], argv, vars_environment());
        complain("%s: command not found", argv[0]);
        _exit(127);
    }
    execve(path, argv, vars_environment());
    if (errno == ENOEXEC) {     /* a script that does not say what it is for */
        size_t count = 0;
        char **new;

        while (argv[count])
            count++;
        new = xmalloc((count + 2) * sizeof(*new));
        new[0] = (char *)"sh";
        memcpy(new + 1, argv, (count + 1) * sizeof(*new));
        new[1] = path;
        execve("/bin/sh", new, vars_environment());
    }
    if (errno != ENOENT)
        status = 126;
    if (errno == EACCES && stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        errno = EISDIR;
    complain("%s: %s", argv[0], strerror(errno));
    _exit(status);
}

/* ---------------------------------------------------------- functions ------ */

const struct function *functions(void)
{
    return function_list;
}

const struct function *function_find(const char *name)
{
    const struct function *f = function_list;

    while (f && strcmp(f->name, name))
        f = f->next;
    return f;
}

bool function_unset(const char *name)
{
    for (struct function **at = &function_list; *at; at = &(*at)->next) {
        struct function *f = *at;

        if (strcmp(f->name, name))
            continue;
        *at = f->next;
        arena_put(f->body->arena);
        free(f->name);
        free(f);
        return true;
    }
    return false;
}

static void function_set(const char *name, struct node *body)
{
    struct function *f = xmalloc(sizeof(*f));

    arena_get(body->arena);
    function_unset(name);
    *f = (struct function){ .next = function_list, .name = xstrdup(name), .body = body };
    function_list = f;
}

static int call(const struct function *f, const struct list *words)
{
    struct node *body = f->body;
    struct list outer = shell.arguments;
    struct arena *arena = body->arena;
    unsigned loops = shell.loops;
    int status;

    if (shell.calls == MAX_CALLS) {
        fail("%s: too many functions call each other", f->name);
        return 1;
    }
    shell.arguments = (struct list){ 0 };
    for (size_t i = 1; i < words->count; i++)
        list_add(&shell.arguments, xstrdup(words->items[i]));
    shell.loops = 0;
    shell.calls++;
    arena_get(arena);           /* it may define itself anew */
    status = run(body, 0);
    arena_put(arena);
    shell.calls--;
    shell.loops = loops;
    list_free(&shell.arguments);
    shell.arguments = outer;
    if (shell.unwind == UNWIND_RETURN) {
        shell.unwind = UNWIND_NONE;
        status = shell.status;
    }
    return status;
}

/* ----------------------------------------------------- simple commands ----- */

static void assign(const struct word *w, bool for_command)
{
    for (; w && !shell.unwind; w = w->next) {
        size_t length = name_length(w->text), value = length + 1 + (w->text[length] == '+');
        struct text text = { 0 };
        char *expanded = expand_assignment(w->text + value), *name = xstrndup(w->text, length);

        text_add(&text, w->text, value);
        text_add_string(&text, expanded);
        if (!shell.unwind) {
            if (shell.trace)
                fprintf(stderr, "+ %s\n", text.s);
            if (for_command)
                scope_save(name);
            if (var_assign(text.s) && for_command)
                var_add_flags(name, VAR_EXPORT);
        }
        free(name);
        free(expanded);
        text_free(&text);
    }
}

static void trace(const struct list *words)
{
    struct text line = { 0 };
    const char *ps4 = var_get("PS4");

    text_add_string(&line, ps4 ? ps4 : "+ ");
    for (size_t i = 0; i < words->count; i++) {
        if (i)
            text_add_char(&line, ' ');
        quote(&line, words->items[i]);
    }
    fprintf(stderr, "%s\n", line.s);
    text_free(&line);
}

static int run_builtin(const struct builtin *b, const struct list *words)
{
    int status = b->run((int)words->count, words->items);

    if (fflush(stdout) != 0 && !status) {
        complain("%s: %s", b->name, strerror(errno));
        status = 1;
    }
    clearerr(stdout);
    return status;
}

/* A directory on its own means that the user wants to go there. */
static bool is_directory_name(const struct list *words)
{
    struct stat st;
    char *program;

    if (!shell.interactive || words->count != 1)
        return false;
    program = find_program(words->items[0]);
    free(program);
    return !program && stat(words->items[0], &st) == 0 && S_ISDIR(st.st_mode);
}

static int start_program(const struct node *n, const struct list *words, int flags)
{
    struct job *j = NULL;

    if (!(flags & RUN_LAST) || traps_exist()) {
        pid_t pid;

        j = job_create(n->text ? n->text : words->items[0], false);
        pid = job_fork(j);
        if (pid < 0) {
            job_wait(j);
            return 126;
        }
        if (pid > 0)
            return job_wait(j);
    }
    if (!redirect(n->redirects, true))
        _exit(1);
    scope_begin();
    assign(n->assignments, true);
    if (shell.unwind)
        _exit(1);
    run_program(words->items);
}

static int run_words(const struct node *n, struct list *words, int flags)
{
    const struct builtin *b = builtin_find(words->items[0]);
    const struct function *f = b && b->special ? NULL : function_find(words->items[0]);
    bool keep = b && !f && !strcmp(b->name, "exec");
    int status;

    if (!b && !f && is_directory_name(words)) {
        char *move[] = { (char *)"cd", words->items[0], NULL };

        return builtin_find("cd")->run(2, move);
    }
    if (!b && !f)
        return start_program(n, words, flags);

    if (!redirect(n->redirects, keep)) {
        if (b && b->special && !shell.interactive)
            shell.unwind = UNWIND_EXIT;
        return 1;
    }
    /* What is assigned ahead of a special builtin stays. */
    if (b && !f && b->special) {
        assign(n->assignments, false);
        status = shell.unwind ? 1 : run_builtin(b, words);
    } else {
        /* `local` needs the scope of its function, so a builtin only gets one if it has to. */
        bool scope = f || n->assignments;

        if (scope)
            scope_begin();
        assign(n->assignments, true);
        status = shell.unwind ? 1 : f ? call(f, words) : run_builtin(b, words);
        if (scope)
            scope_end();
    }
    if (!keep)
        redirect_undo();
    return status;
}

static int run_simple(const struct node *n, int flags)
{
    struct list words = { 0 };
    int status = 1;

    captured = -1;
    expand_words(n->words, &words);
    if (shell.unwind) {
        status = shell.status ? shell.status : 1;
    } else if (words.count) {
        if (shell.trace)
            trace(&words);
        status = run_words(n, &words, flags);
    } else if (redirect(n->redirects, false)) {
        assign(n->assignments, false);
        redirect_undo();
        status = shell.unwind ? 1 : captured >= 0 ? captured : 0;
    }
    list_free(&words);
    return status;
}

int run_command(int argc, char **argv)
{
    const struct builtin *b = builtin_find(argv[0]);
    struct list words = { .items = argv, .count = (size_t)argc };
    struct node n = { .type = NODE_COMMAND };

    return b ? run_builtin(b, &words) : start_program(&n, &words, 0);
}

/* -------------------------------------------------- several processes ------ */

static int run_pipe(const struct node *n)
{
    struct job *j = job_create(n->text ? n->text : "", false);
    int input = -1;

    for (struct node *command = n->list; command; command = command->next) {
        int ends[2] = { -1, -1 };
        pid_t pid;

        if (command->next && pipe2(ends, O_CLOEXEC) < 0) {
            complain("cannot make a pipe: %s", strerror(errno));
            break;
        }
        pid = job_fork(j);
        if (pid == 0) {
            if (input >= 0)
                dup2(input, STDIN_FILENO);
            if (ends[1] >= 0)
                dup2(ends[1], STDOUT_FILENO);
            close(input);
            close(ends[0]);
            close(ends[1]);
            shell_exit(run(command, RUN_LAST));
        }
        if (input >= 0)
            close(input);
        if (ends[1] >= 0)
            close(ends[1]);
        input = ends[0];
        if (pid < 0)
            break;
    }
    if (input >= 0)
        close(input);
    return job_wait(j);
}

static int run_background(const struct node *n)
{
    struct job *j = job_create(n->text ? n->text : "", true);

    if (job_fork(j) == 0)
        shell_exit(run(n->left, RUN_LAST));
    job_detach(j);
    return 0;
}

static int run_subshell(const struct node *n, int flags)
{
    struct job *j;
    pid_t pid;

    if (!(flags & RUN_LAST)) {
        j = job_create(n->text ? n->text : "( )", false);
        pid = job_fork(j);
        if (pid)
            return job_wait(j);
    }
    if (!redirect(n->redirects, true))
        _exit(1);
    shell_exit(run(n->left, RUN_LAST));
}

char *run_capture(const char *command)
{
    struct job *j = job_create(NULL, false);
    struct text output = { 0 };
    char buffer[4096];
    int ends[2];
    pid_t pid;

    if (pipe2(ends, O_CLOEXEC) < 0) {
        fail("cannot make a pipe: %s", strerror(errno));
        job_wait(j);
        return xstrdup("");
    }
    pid = job_fork(j);
    if (pid == 0) {
        dup2(ends[1], STDOUT_FILENO);
        close(ends[0]);
        close(ends[1]);
        shell_exit(run_string(command));
    }
    close(ends[1]);
    for (;;) {
        ssize_t n = read(ends[0], buffer, sizeof(buffer));

        if (n < 0 && errno == EINTR && !interrupted())
            continue;
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++)
            if (buffer[i])      /* a variable cannot have this one */
                text_add_char(&output, buffer[i]);
    }
    close(ends[0]);
    captured = job_wait(j);
    while (output.length && output.s[output.length - 1] == '\n')
        output.s[--output.length] = '\0';
    return text_take(&output);
}

/* ------------------------------------------------------ control flow ------- */

static bool stop(void)
{
    traps_run();
    if (interrupted())
        shell.unwind = UNWIND_ABORT;
    return shell.unwind != UNWIND_NONE;
}

/* Something whose failure is not an error. */
static int run_tested(struct node *n)
{
    int status;

    shell.tested++;
    status = run(n, 0);
    shell.tested--;
    return status;
}

/* After one turn of a loop: whether it goes on. */
static bool loop_goes_on(void)
{
    stop();
    if (shell.unwind == UNWIND_BREAK || shell.unwind == UNWIND_CONTINUE) {
        bool goes_on = shell.unwind == UNWIND_CONTINUE;

        if (shell.unwind_loops > 1) {
            shell.unwind_loops--;
            return false;
        }
        shell.unwind = UNWIND_NONE;
        return goes_on;
    }
    return shell.unwind == UNWIND_NONE;
}

static int run_while(const struct node *n)
{
    int status = 0;

    shell.loops++;
    for (;;) {
        int condition = run_tested(n->condition);

        if (shell.unwind) {
            if (!loop_goes_on())
                break;
            continue;
        }
        if ((condition == 0) != (n->type == NODE_WHILE))
            break;
        status = run(n->left, 0);
        if (!loop_goes_on())
            break;
    }
    shell.loops--;
    return status;
}

static int run_for(const struct node *n)
{
    struct list words = { 0 };
    int status = 0;

    if (n->all_arguments)
        for (size_t i = 0; i < shell.arguments.count; i++)
            list_add(&words, xstrdup(shell.arguments.items[i]));
    else
        expand_words(n->words, &words);
    shell.loops++;
    for (size_t i = 0; i < words.count && !shell.unwind; i++) {
        if (!var_set(n->name, words.items[i]))
            break;
        status = run(n->left, 0);
        if (!loop_goes_on())
            break;
    }
    shell.loops--;
    list_free(&words);
    return status;
}

static int run_case(const struct node *n)
{
    char *word = expand_string(n->words->text);
    bool found = false;
    int status = 0;

    for (const struct case_item *item = n->items; item && !shell.unwind; item = item->next) {
        for (const struct word *w = item->patterns; w && !found; w = w->next) {
            char *pattern = expand_pattern(w->text);

            found = fnmatch(pattern, word, 0) == 0;
            free(pattern);
        }
        if (!found)
            continue;
        status = item->body ? run(item->body, 0) : 0;
        if (!item->fall_through)
            break;
    }
    free(word);
    return status;
}

static int run_compound(const struct node *n, int flags)
{
    char *text;
    long value;

    switch (n->type) {
    case NODE_GROUP:
        return run(n->left, n->redirects ? 0 : flags);
    case NODE_IF:
        if (run_tested(n->condition) == 0)
            return shell.unwind ? shell.status : run(n->left, 0);
        return shell.unwind ? shell.status : n->right ? run(n->right, 0) : 0;
    case NODE_WHILE: case NODE_UNTIL:
        return run_while(n);
    case NODE_FOR:
        return run_for(n);
    case NODE_CASE:
        return run_case(n);
    case NODE_CONDITION:
        return test_words(n->words);
    default:                    /* NODE_ARITHMETIC */
        text = expand_text(n->name);
        value = arithmetic(text);
        free(text);
        return value == 0;
    }
}

int run(struct node *n, int flags)
{
    bool can_fail = false;
    int status = 0;

    for (; n && n->type == NODE_SEQUENCE; n = n->right) {
        run(n->left, 0);
        if (stop())
            return shell.status;
    }
    if (!n || stop())
        return shell.status;

    shell.line = n->line;
    switch (n->type) {
    case NODE_COMMAND:
        status = run_simple(n, flags);
        can_fail = true;
        break;
    case NODE_PIPE:
        status = run_pipe(n);
        can_fail = true;
        break;
    case NODE_AND: case NODE_OR:
        status = run_tested(n->left);
        if (!stop() && (status == 0) == (n->type == NODE_AND))
            status = run(n->right, flags);
        break;
    case NODE_NOT:
        status = !run_tested(n->left);
        break;
    case NODE_BACKGROUND:
        status = run_background(n);
        break;
    case NODE_SUBSHELL:
        status = run_subshell(n, flags);
        can_fail = true;
        break;
    case NODE_FUNCTION:
        function_set(n->name, n->left);
        break;
    default:
        can_fail = n->type == NODE_CONDITION || n->type == NODE_ARITHMETIC;
        if (!n->redirects) {
            status = run_compound(n, flags);
        } else if (redirect(n->redirects, false)) {
            status = run_compound(n, 0);
            redirect_undo();
        } else {
            status = 1;
        }
    }
    /* `exit` and `return` have set the status already. */
    if (shell.unwind == UNWIND_EXIT || shell.unwind == UNWIND_RETURN)
        return shell.status;
    shell.status = status;
    if (can_fail && status && shell.exit_on_error && !shell.tested && !shell.unwind)
        shell.unwind = UNWIND_EXIT;
    return status;
}

/* ------------------------------------------------------------- sources ----- */

int run_source(struct source *s)
{
    bool typed = s->more == terminal_more;

    while (!shell.unwind) {
        struct arena *arena = arena_create();
        struct node *n;
        enum parse_result result = parse(s, arena, &n);
        bool cancelled = typed && interrupted();        /* ^C instead of a command */

        if (shell.verbose && !typed)
            fwrite(s->text, 1, s->at, stderr);
        if (cancelled) {
            s->at = s->length;
        } else if (result == PARSE_ERROR) {
            shell.status = 2;
            s->at = s->length;
            shell.unwind = shell.interactive ? UNWIND_ABORT : UNWIND_EXIT;
        } else if (result == PARSE_OK && n && !shell.no_run) {
            run(n, 0);
        }
        arena_put(arena);
        stop();
        if (typed && shell.unwind != UNWIND_EXIT && shell.unwind) {
            if (interrupted())
                shell.status = 130;
            interrupt_clear();
            shell.unwind = UNWIND_NONE;
        }
        if (result == PARSE_END && !cancelled)
            break;
    }
    return shell.status;
}

int run_string(const char *text)
{
    struct source s = { 0 };

    source_add(&s, text, strlen(text));
    shell.status = *text ? shell.status : 0;
    run_source(&s);
    source_free(&s);
    return shell.status;
}

int run_file(const char *path)
{
    struct source s = { .line = 1 };
    char buffer[4096];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return -1;
    while ((n = read(fd, buffer, sizeof(buffer))) > 0)
        source_add(&s, buffer, (size_t)n);
    close(fd);
    if (n < 0) {
        source_free(&s);
        return -1;
    }
    shell.status = 0;
    run_source(&s);
    source_free(&s);
    if (shell.unwind == UNWIND_RETURN)
        shell.unwind = UNWIND_NONE;
    return shell.status;
}

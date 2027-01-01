/*
 * find.c - look for files in directories.
 *
 * What comes after the paths is an expression: tests and actions, which are true or false. It is
 * read into a tree, and that is evaluated for each file.
 */
#include "util.h"
#include "files.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct file {
    const char *path, *name;
    struct stat st;
    long level;
};

struct node {
    bool (*test)(const struct node *node, const struct file *file);
    struct node *left, *right;
    const char *text;
    char **command;             /* -exec */
    int words;
    bool together;              /* -exec ... + */
    char **paths;               /* which are waiting for it */
    size_t path_count, path_bytes;
    long long number, unit;
    int sign;                   /* -1 for less than the number, and 1 for more */
    struct timespec time;
    struct node *next;          /* of those with `together` */
};

static long deepest = LONG_MAX, least;
static bool depth_first, one_filesystem, follow, prune, quit, has_action;
static struct node *waiting;
static int status;

static void failed(const char *path)
{
    cu_perror("find", path);
    status = 1;
}

static void stop(const char *message, const char *word)
{
    fprintf(stderr, "find: %s%s\n", word ? word : "", message);
    exit(1);
}

/* ---------------------------------------------------------------- tests --- */

static bool compare(const struct node *node, long long value)
{
    return node->sign < 0 ? value < node->number : node->sign > 0 ? value > node->number
                                                                  : value == node->number;
}

static bool test_and(const struct node *n, const struct file *f)
{
    return n->left->test(n->left, f) && n->right->test(n->right, f);
}

static bool test_or(const struct node *n, const struct file *f)
{
    return n->left->test(n->left, f) || n->right->test(n->right, f);
}

static bool test_comma(const struct node *n, const struct file *f)
{
    n->left->test(n->left, f);
    return n->right->test(n->right, f);
}

static bool test_not(const struct node *n, const struct file *f)
{
    return !n->left->test(n->left, f);
}

static bool test_true(const struct node *n, const struct file *f)
{
    (void)n, (void)f;
    return true;
}

static bool test_false(const struct node *n, const struct file *f)
{
    (void)n, (void)f;
    return false;
}

static bool test_name(const struct node *n, const struct file *f)
{
    return !fnmatch(n->text, f->name, 0);
}

static bool test_any_name(const struct node *n, const struct file *f)
{
    return !fnmatch(n->text, f->name, FNM_CASEFOLD);
}

static bool test_path(const struct node *n, const struct file *f)
{
    return !fnmatch(n->text, f->path, 0);
}

static bool test_type(const struct node *n, const struct file *f)
{
    static const struct { char letter; mode_t type; } types[] = {
        { 'f', S_IFREG }, { 'd', S_IFDIR }, { 'l', S_IFLNK }, { 'c', S_IFCHR },
        { 'b', S_IFBLK }, { 'p', S_IFIFO }, { 's', S_IFSOCK },
    };

    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++)
        if ((f->st.st_mode & S_IFMT) == types[i].type)
            return strchr(n->text, types[i].letter) != NULL;
    return false;
}

static bool test_size(const struct node *n, const struct file *f)
{
    return compare(n, ((long long)f->st.st_size + n->unit - 1) / n->unit);
}

static bool test_age(const struct node *n, const struct file *f)
{
    static time_t now;

    if (!now)
        now = time(NULL);
    return compare(n, (now - f->st.st_mtim.tv_sec) / n->unit);
}

static bool test_newer(const struct node *n, const struct file *f)
{
    const struct timespec *t = &f->st.st_mtim;

    return t->tv_sec > n->time.tv_sec ||
           (t->tv_sec == n->time.tv_sec && t->tv_nsec > n->time.tv_nsec);
}

/* 644 is all of them, -644 at least these, and /022 any of these. */
static bool test_permissions(const struct node *n, const struct file *f)
{
    mode_t has = f->st.st_mode & 07777, wanted = (mode_t)n->number;

    return n->sign < 0 ? (has & wanted) == wanted
         : n->sign > 0 ? !wanted || (has & wanted) : has == wanted;
}

static bool test_user(const struct node *n, const struct file *f)
{
    return f->st.st_uid == (uid_t)n->number;
}

static bool test_group(const struct node *n, const struct file *f)
{
    return f->st.st_gid == (gid_t)n->number;
}

static bool test_links(const struct node *n, const struct file *f)
{
    return compare(n, (long long)f->st.st_nlink);
}

static bool test_inode(const struct node *n, const struct file *f)
{
    return compare(n, (long long)f->st.st_ino);
}

static bool test_empty(const struct node *n, const struct file *f)
{
    struct dirent *entry;
    bool empty = true;
    DIR *dir;

    (void)n;
    if (!S_ISDIR(f->st.st_mode))
        return S_ISREG(f->st.st_mode) && !f->st.st_size;
    dir = opendir(f->path);
    if (!dir) {
        failed(f->path);
        return false;
    }
    while (empty && (entry = readdir(dir)) != NULL)
        empty = !strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..");
    closedir(dir);
    return empty;
}

/* -------------------------------------------------------------- actions --- */

static bool do_print(const struct node *n, const struct file *f)
{
    printf("%s%c", f->path, (char)n->number);
    return true;
}

static bool do_prune(const struct node *n, const struct file *f)
{
    (void)n, (void)f;
    prune = true;
    return true;
}

static bool do_quit(const struct node *n, const struct file *f)
{
    (void)n, (void)f;
    quit = true;
    return true;
}

static bool do_delete(const struct node *n, const struct file *f)
{
    (void)n;
    if (!strcmp(f->path, "."))
        return true;
    if ((S_ISDIR(f->st.st_mode) ? rmdir : unlink)(f->path) == 0)
        return true;
    failed(f->path);
    return false;
}

static bool run(char **command)
{
    int result;
    pid_t pid;

    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        execvp(command[0], command);
        cu_perror("find", command[0]);
        _exit(127);
    }
    if (pid < 0) {
        failed("fork");
        return false;
    }
    while (waitpid(pid, &result, 0) < 0 && errno == EINTR)
        ;
    return WIFEXITED(result) && !WEXITSTATUS(result);
}

static char *put_path(const char *word, const char *path)
{
    size_t length = 0;
    char *out = cu_allocate(1);

    while (*word) {
        bool here = word[0] == '{' && word[1] == '}';
        size_t n = here ? strlen(path) : 1;

        out = cu_resize(out, length + n + 1);
        memcpy(out + length, here ? path : word, n);
        length += n;
        word += here ? 2 : 1;
    }
    out[length] = '\0';
    return out;
}

static void run_waiting(struct node *n)
{
    char **command;

    if (!n->path_count)
        return;
    command = cu_allocate(((size_t)n->words + n->path_count + 1) * sizeof(*command));
    memcpy(command, n->command, (size_t)n->words * sizeof(*command));
    memcpy(command + n->words, n->paths, n->path_count * sizeof(*command));
    command[(size_t)n->words + n->path_count] = NULL;
    if (!run(command))
        status = 1;
    while (n->path_count)
        free(n->paths[--n->path_count]);
    n->path_bytes = 0;
    free(command);
}

#define MAX_PATHS 1000
#define MAX_BYTES 100000

static bool do_exec(const struct node *node, const struct file *f)
{
    struct node *n = (struct node *)node;
    char **command;
    bool ok;

    if (n->text && !cu_confirm("%s %s? ", n->command[0], f->path))
        return false;
    if (n->together) {
        n->paths[n->path_count++] = cu_copy_string(f->path);
        n->path_bytes += strlen(f->path) + 1;
        if (n->path_count == MAX_PATHS || n->path_bytes > MAX_BYTES)
            run_waiting(n);
        return true;
    }
    command = cu_allocate(((size_t)n->words + 1) * sizeof(*command));
    for (int i = 0; i < n->words; i++)
        command[i] = put_path(n->command[i], f->path);
    command[n->words] = NULL;
    ok = run(command);
    for (int i = 0; i < n->words; i++)
        free(command[i]);
    free(command);
    return ok;
}

/* ----------------------------------------------------------- expression --- */

static char **words;            /* what is left to read */

static struct node *new_node(bool (*test)(const struct node *, const struct file *))
{
    struct node *node = cu_allocate(sizeof(*node));

    memset(node, 0, sizeof(*node));
    node->test = test;
    return node;
}

static const char *next_argument(const char *name)
{
    if (!*words)
        stop(" needs an argument", name);
    return *words++;
}

/* 5, +5 or -5, and what follows it. */
static const char *parse_number(struct node *n, const char *text)
{
    char *end;

    n->sign = *text == '+' ? 1 : *text == '-' ? -1 : 0;
    text += n->sign != 0;
    n->number = strtoll(text, &end, 10);
    if (end == text || n->number < 0)
        stop(" is not a number", text);
    return end;
}

static struct node *parse_exec(const char *name)
{
    struct node *n = new_node(do_exec);

    has_action = true;
    n->text = !strcmp(name, "-ok") ? name : NULL;
    n->command = words;
    while (*words && strcmp(*words, ";") &&
           !(!strcmp(*words, "+") && words > n->command && !strcmp(words[-1], "{}")))
        words++;
    if (!*words || words == n->command)
        stop(" needs a command, and ; or {} + at its end", name);
    n->words = (int)(words - n->command);
    n->together = **words == '+';
    if (n->together) {
        n->words--;
        n->paths = cu_allocate(MAX_PATHS * sizeof(*n->paths));
        n->next = waiting;
        waiting = n;
    }
    words++;
    return n;
}

static const struct {
    const char *name;
    bool (*test)(const struct node *, const struct file *);
    enum { NOTHING, TEXT, NUMBER, SIZE, MODE, USER, GROUP, LIKE } argument;
    long long unit;             /* or what ends the line, for -print */
    bool action;
} tests[] = {
    { "-name", test_name, TEXT, 0, false },
    { "-iname", test_any_name, TEXT, 0, false },
    { "-path", test_path, TEXT, 0, false },
    { "-type", test_type, TEXT, 0, false },
    { "-size", test_size, SIZE, 512, false },
    { "-mtime", test_age, NUMBER, 86400, false },
    { "-mmin", test_age, NUMBER, 60, false },
    { "-newer", test_newer, LIKE, 0, false },
    { "-perm", test_permissions, MODE, 0, false },
    { "-user", test_user, USER, 0, false },
    { "-group", test_group, GROUP, 0, false },
    { "-links", test_links, NUMBER, 0, false },
    { "-inum", test_inode, NUMBER, 0, false },
    { "-empty", test_empty, NOTHING, 0, false },
    { "-true", test_true, NOTHING, 0, false },
    { "-false", test_false, NOTHING, 0, false },
    { "-print", do_print, NOTHING, '\n', true },
    { "-print0", do_print, NOTHING, '\0', true },
    { "-prune", do_prune, NOTHING, 0, false },
    { "-quit", do_quit, NOTHING, 0, false },
    { "-delete", do_delete, NOTHING, 0, true },
};

static void read_argument(struct node *n, int kind, const char *text)
{
    static const struct { char letter; long long bytes; } sizes[] = {
        { 'c', 1 }, { 'w', 2 }, { 'b', 512 }, { 'k', 1 << 10 }, { 'M', 1 << 20 },
        { 'G', 1 << 30 },
    };
    const struct passwd *user;
    const struct group *group;
    struct stat st;
    mode_t mode;

    switch (kind) {
    case TEXT:
        n->text = text;
        break;
    case NUMBER:
        if (*parse_number(n, text))
            stop(" is not a number", text);
        break;
    case SIZE:
        text = parse_number(n, text);
        for (size_t i = 0; *text && i < sizeof(sizes) / sizeof(*sizes); i++)
            if (*text == sizes[i].letter)
                n->unit = sizes[i].bytes;
        if (*text && (text[1] || !strchr("cwbkMG", *text)))
            stop(" is no unit", text);
        break;
    case MODE:
        n->sign = *text == '-' ? -1 : *text == '/' ? 1 : 0;
        if (!cu_parse_mode(text + (n->sign != 0), 0, false, 0, &mode))
            stop(" is not a mode", text);
        n->number = mode;
        break;
    case USER:
        user = getpwnam(text);
        if (!user && !isdigit((unsigned char)*text))
            stop(" is no user", text);
        n->number = user ? (long long)user->pw_uid : atoll(text);
        break;
    case GROUP:
        group = getgrnam(text);
        if (!group && !isdigit((unsigned char)*text))
            stop(" is no group", text);
        n->number = group ? (long long)group->gr_gid : atoll(text);
        break;
    case LIKE:
        if (stat(text, &st) < 0) {
            cu_perror("find", text);
            exit(1);
        }
        n->time = st.st_mtim;
        break;
    }
}

static struct node *parse_comma(void);

static struct node *parse_one(void)
{
    const char *word = *words++;
    struct node *n;

    if (!strcmp(word, "!") || !strcmp(word, "-not")) {
        if (!*words)
            stop(" needs something after it", word);
        n = new_node(test_not);
        n->left = parse_one();
        return n;
    }
    if (!strcmp(word, "(")) {
        n = parse_comma();
        if (!*words || strcmp(*words++, ")"))
            stop("a ( has no )", NULL);
        return n;
    }
    if (!strcmp(word, "-exec") || !strcmp(word, "-ok"))
        return parse_exec(word);
    /* These are about all of it, and always true. */
    if (!strcmp(word, "-maxdepth") || !strcmp(word, "-mindepth")) {
        n = new_node(test_true);
        parse_number(n, next_argument(word));
        *(word[2] == 'a' ? &deepest : &least) = (long)n->number;
        return n;
    }
    if (!strcmp(word, "-depth") || !strcmp(word, "-xdev") || !strcmp(word, "-mount")) {
        *(word[1] == 'd' ? &depth_first : &one_filesystem) = true;
        return new_node(test_true);
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        if (strcmp(word, tests[i].name))
            continue;
        n = new_node(tests[i].test);
        n->unit = tests[i].unit;
        n->number = tests[i].unit;
        if (tests[i].argument != NOTHING)
            read_argument(n, tests[i].argument, next_argument(word));
        has_action |= tests[i].action;
        /* A directory has to be empty before it can go. */
        depth_first |= tests[i].test == do_delete;
        return n;
    }
    stop(": there is no such test", word);
    return NULL;
}

static bool take(const char *a, const char *b)
{
    if (!*words || (strcmp(*words, a) && strcmp(*words, b)))
        return false;
    words++;
    return true;
}

static struct node *join(bool (*test)(const struct node *, const struct file *),
                         struct node *left, struct node *right)
{
    struct node *n = new_node(test);

    n->left = left;
    n->right = right;
    return n;
}

static struct node *parse_and(void)
{
    struct node *n;

    if (!*words || !strcmp(*words, ")"))
        stop("something is missing in the expression", NULL);
    n = parse_one();
    while (*words && strcmp(*words, ")") && strcmp(*words, "-o") && strcmp(*words, "-or") &&
           strcmp(*words, ",")) {
        take("-a", "-and");
        if (!*words)
            stop("something is missing in the expression", NULL);
        n = join(test_and, n, parse_one());
    }
    return n;
}

static struct node *parse_or(void)
{
    struct node *n = parse_and();

    while (take("-o", "-or"))
        n = join(test_or, n, parse_and());
    return n;
}

static struct node *parse_comma(void)
{
    struct node *n = parse_or();

    while (take(",", ","))
        n = join(test_comma, n, parse_or());
    return n;
}

/* ----------------------------------------------------------------- walk --- */

static void walk(const struct node *expression, const char *path, const char *name, long level,
                 dev_t dev)
{
    struct file file = { .path = path, .name = name, .level = level };
    struct dirent *entry;
    DIR *dir;

    if ((follow ? stat : lstat)(path, &file.st) < 0 && (!follow || lstat(path, &file.st) < 0)) {
        failed(path);
        return;
    }
    prune = false;
    if (!depth_first && level >= least)
        expression->test(expression, &file);
    if (S_ISDIR(file.st.st_mode) && !prune && !quit && level < deepest &&
        !(one_filesystem && level && file.st.st_dev != dev)) {
        dir = opendir(path);
        if (!dir)
            failed(path);
        while (dir && !quit && (entry = readdir(dir)) != NULL) {
            char *full;

            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            full = cu_join(path, entry->d_name);
            walk(expression, full, entry->d_name, level + 1, file.st.st_dev);
            free(full);
        }
        if (dir)
            closedir(dir);
    }
    if (depth_first && !quit && level >= least)
        expression->test(expression, &file);
}

static int help(void)
{
    puts("usage: find [-L] [path...] [expression]\n"
         "Look for files in directories, and print them or do something else with them.\n\n"
         "Tests:    -name -iname -path PATTERN, -type fdlcbps, -size [+-]N[ckMG], -empty,\n"
         "          -mtime -mmin [+-]N, -newer FILE, -perm [-/]MODE, -user -group NAME,\n"
         "          -links -inum [+-]N, -true, -false\n"
         "Actions:  -print, -print0, -delete, -prune, -quit,\n"
         "          -exec COMMAND {} ;  -exec COMMAND {} +  -ok COMMAND {} ;\n"
         "Options:  -maxdepth N, -mindepth N, -depth, -xdev\n"
         "Together: ! A, A B, A -o B, A , B, ( A )\n\n"
         "+N is more than N, and -N is less.");
    return 0;
}

int main(int argc, char **argv)
{
    static char *here[] = { ".", NULL };
    char **paths = argv + 1, **path;
    struct node *expression, *print;
    int count = 0;

    if (argc > 1 && !strcmp(argv[1], "--help"))
        return help();
    while (*paths && (!strcmp(*paths, "-L") || !strcmp(*paths, "-P") || !strcmp(*paths, "-H")))
        follow = (*paths++)[1] == 'L';
    while (paths[count] && paths[count][0] != '-' && strcmp(paths[count], "(") &&
           strcmp(paths[count], "!"))
        count++;
    words = paths + count;
    expression = *words ? parse_comma() : new_node(test_true);
    if (*words)
        stop(": this was not expected", *words);
    if (!has_action) {
        print = new_node(do_print);
        print->number = '\n';
        expression = join(test_and, expression, print);
    }
    if (!count) {
        paths = here;
        count = 1;
    }
    for (path = paths; count-- && !quit; path++) {
        const char *name = strrchr(*path, '/');

        walk(expression, *path, name && name[1] ? name + 1 : *path, 0, 0);
    }
    for (; waiting; waiting = waiting->next)
        run_waiting(waiting);
    return cu_finish("find", status, 1);
}

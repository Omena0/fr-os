/*
 * sh.h - what the parts of the shell share.
 *
 * A command goes through parse.c, which makes a tree of nodes with the words as they were
 * typed, and run.c, which walks over it. Only then expand.c turns the words into arguments, as
 * they depend on what ran before.
 */
#ifndef SH_H
#define SH_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* --------------------------------------------------------------- memory.c -- */

/* These end the shell when there is no memory. */
void *xmalloc(size_t size);
void *xrealloc(void *old, size_t size);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t length);

/* A string that grows. `s` has a 0 at the end, or is NULL as long as nothing was added. */
struct text {
    char *s;
    size_t length, size;
};
void text_add(struct text *t, const char *s, size_t length);
void text_add_string(struct text *t, const char *s);
void text_add_char(struct text *t, char c);
char *text_take(struct text *t);            /* the string, which the caller frees */
void text_free(struct text *t);

/* A list of strings, with NULL at the end. */
struct list {
    char **items;
    size_t count, size;
};
void list_add(struct list *l, char *item);  /* takes the string over */
void list_free(struct list *l);

/* Memory that is freed together: that of a command. Functions keep theirs. */
struct arena {
    struct arena_block *blocks;
    unsigned references;
};
struct arena *arena_create(void);
void arena_get(struct arena *a);
void arena_put(struct arena *a);            /* NULL is allowed */
void *arena_alloc(struct arena *a, size_t size);        /* zeroed */
char *arena_copy(struct arena *a, const char *s, size_t length);

/* ---------------------------------------------------------------- parse.c -- */

struct word {
    struct word *next;
    char *text;                 /* with its quotes */
};

enum redirect_type {
    REDIRECT_IN, REDIRECT_OUT, REDIRECT_CLOBBER, REDIRECT_APPEND, REDIRECT_BOTH,
    REDIRECT_COPY,              /* <& and >& */
    REDIRECT_HERE, REDIRECT_HERE_STRING,
    REDIRECT_OUT_ERR, REDIRECT_APPEND_ERR,      /* &> and &>> */
};

struct redirect {
    struct redirect *next;
    enum redirect_type type;
    int fd;
    char *target;               /* a word, or the text of a here-document */
    char *end;                  /* the line that ends the text */
    bool literal;               /* nothing is expanded in the text */
    bool strip_tabs;
};

enum node_type {
    NODE_COMMAND,               /* assignments, words */
    NODE_PIPE,                  /* list: the commands */
    NODE_AND, NODE_OR,          /* left, right */
    NODE_NOT, NODE_BACKGROUND, NODE_SUBSHELL, NODE_GROUP,       /* left */
    NODE_SEQUENCE,              /* left, right */
    NODE_IF,                    /* condition, left, right */
    NODE_WHILE, NODE_UNTIL,     /* condition, left */
    NODE_FOR,                   /* name, words (or those of the shell), left */
    NODE_CASE,                  /* words: one; items */
    NODE_FUNCTION,              /* name, left */
    NODE_CONDITION,             /* [[ words ]] */
    NODE_ARITHMETIC,            /* (( name )) */
};

struct case_item {
    struct case_item *next;
    struct word *patterns;
    struct node *body;
    bool fall_through;          /* it ends with ;& */
};

struct node {
    enum node_type type;
    struct node *left, *right, *condition;
    struct node *list, *next;
    struct word *words, *assignments;
    struct redirect *redirects;
    struct case_item *items;
    char *name;
    char *text;                 /* of pipelines, as it was typed */
    bool all_arguments;         /* a `for` without `in` */
    unsigned line;
    struct arena *arena;        /* where it is, for functions */
};

/* Where commands come from. */
struct source {
    char *text;
    size_t length, at;
    unsigned line;
    /* Add more text with source_add(), or return false at the end. `first` says that no
     * command has begun. */
    bool (*more)(struct source *s, bool first);
    int fd;                     /* for `more` */
    bool started;
    struct {
        const struct alias *alias;
        size_t end;
    } aliases[16];              /* text that came from them, which does not use them again */
    unsigned alias_count;
};

enum parse_result { PARSE_OK, PARSE_END, PARSE_ERROR };

void source_add(struct source *s, const char *text, size_t length);
void source_free(struct source *s);
/* Read one line of commands. `*out` can be NULL for an empty one. */
enum parse_result parse(struct source *s, struct arena *arena, struct node **out);
/* The length of what begins with this $, ` or quote, up to and with its end. `quoted` is for
 * something between double quotes. */
size_t substitution_length(const char *s, bool quoted);
/* Whether this is a word that begins or ends something, such as `if`. */
bool is_reserved(const char *word);
bool command_follows(const char *word);     /* and a command comes after it */

/* ----------------------------------------------------------------- vars.c -- */

#define VAR_EXPORT      1
#define VAR_READONLY    2

struct variable {
    struct variable *next;
    char *name;
    char *value;                /* NULL: not set */
    unsigned flags;
};

void vars_init(char **environment);
const char *var_get(const char *name);      /* or NULL */
bool var_set(const char *name, const char *value);      /* false: it is read-only */
/* The same with "name=value", also with +=. The value is not expanded. */
bool var_assign(const char *assignment);
void var_add_flags(const char *name, unsigned flags);
void var_remove_flags(const char *name, unsigned flags);
bool var_unset(const char *name);
void vars_print(const char *prefix, unsigned flags);    /* those with all of the flags */
char **vars_environment(void);              /* for execve(); valid until the next call */
size_t name_length(const char *s);          /* of the variable name that it begins with */
bool is_assignment(const char *word);

/* Changes of variables that are undone together: of a function, or for one command. */
void scope_begin(void);
void scope_end(void);
bool scope_exists(void);
void scope_save(const char *name);          /* give it its value back at the end */

struct alias {
    struct alias *next;
    char *name, *value;
};
const struct alias *alias_find(const char *name);
void alias_set(const char *name, const char *value);
bool alias_unset(const char *name);
const struct alias *aliases(void);

/* --------------------------------------------------------------- expand.c -- */

void expand_words(const struct word *words, struct list *out);
char *expand_string(const char *word);      /* as one string, without looking for files */
char *expand_assignment(const char *value); /* the same, with a ~ also after a : */
char *expand_pattern(const char *word);     /* the same, as a pattern for fnmatch() */
char *expand_text(const char *text);        /* here-documents, and arithmetic */
/* Quote a string, so that it means itself. */
void quote(struct text *out, const char *s);

/* ---------------------------------------------------------------- arith.c -- */

long arithmetic(const char *expression);

/* ----------------------------------------------------------------- cond.c -- */

int test_arguments(int argc, char **argv);  /* test(1): 0, 1, or 2 for an error */
int test_words(const struct word *words);   /* [[ ]] */

/* ----------------------------------------------------------------- jobs.c -- */

struct job;

void jobs_init(void);                       /* an interactive shell */
void jobs_leave(void);                      /* in a child that goes on as a shell */
struct job *job_create(const char *text, bool background);
/* fork() for a process of the job. In the child, its signals are as a program wants them. */
pid_t job_fork(struct job *j);
int job_wait(struct job *j);                /* the exit status */
void job_detach(struct job *j);             /* go on without waiting */
void jobs_notify(void);                     /* say which ones have changed */
int builtin_jobs(int argc, char **argv);
int builtin_fg(int argc, char **argv);
int builtin_bg(int argc, char **argv);
int builtin_wait(int argc, char **argv);
int builtin_kill(int argc, char **argv);

/* ---------------------------------------------------------------- traps.c -- */

void traps_init(void);
void traps_reset(void);                     /* in a child */
void traps_run(void);                       /* those of signals that came */
void traps_exit(void);                      /* that of the end of the shell */
bool traps_exist(void);
bool interrupted(void);                     /* ^C: what runs has to end */
void interrupt_clear(void);
int signal_number(const char *name);        /* or -1 */
const char *signal_name(int number);        /* without SIG, or NULL */
int builtin_trap(int argc, char **argv);

/* --------------------------------------------------------------- limits.c -- */

int builtin_ulimit(int argc, char **argv);

/* ------------------------------------------------------------- builtins.c -- */

struct builtin {
    const char *name;
    int (*run)(int argc, char **argv);
    bool special;               /* assignments ahead of it stay, and it wins over functions */
};
const struct builtin *builtin_find(const char *name);
const struct builtin *builtins(size_t *count);

/* ------------------------------------------------------------------ run.c -- */

struct function {
    struct function *next;
    char *name;
    struct node *body;
};

enum { RUN_LAST = 1 };          /* the process ends after this, so a program can take it over */

int run(struct node *n, int flags);
/* Everything of a source. Returns the last status. */
int run_source(struct source *s);
int run_string(const char *text);
char *run_capture(const char *text);        /* what it prints, without the last newlines */
int run_file(const char *path);             /* -1 and errno if it cannot be read */
void run_program(char **argv) __attribute__((noreturn));
int run_command(int argc, char **argv);     /* a program or builtin, but no function */
char *find_program(const char *name);       /* on PATH, or NULL */
const struct function *functions(void);
const struct function *function_find(const char *name);
bool function_unset(const char *name);
bool redirect(const struct redirect *r, bool keep);
void redirect_undo(void);

/* --------------------------------------------------------------- history.c -- */

void history_init(void);                    /* read the file of the user */
void history_add(const char *line);
size_t history_count(void);
const char *history_get(size_t i);          /* 0 is the oldest one */

/* ------------------------------------------------------------- terminal.c -- */

/* Read a line into `s`, with the keys of a line editor. */
bool terminal_more(struct source *s, bool first);

/* ------------------------------------------------------------------- sh.c -- */

/* What has to happen instead of the next command. */
enum unwind { UNWIND_NONE, UNWIND_BREAK, UNWIND_CONTINUE, UNWIND_RETURN, UNWIND_ABORT,
              UNWIND_EXIT };

struct shell {
    char *name;                 /* $0 */
    struct list arguments;      /* $1 and so on */
    unsigned line;              /* $LINENO */
    int status;                 /* $? */
    pid_t pid, last_background; /* $$ and $! */
    bool interactive, login;
    bool monitor;               /* job control */
    /* The options of `set`. */
    bool exit_on_error, no_unset, trace, no_glob, no_clobber, export_all, verbose, no_run,
         pipe_fail;
    enum unwind unwind;
    unsigned unwind_loops;
    unsigned loops, calls;      /* that are running */
    unsigned tested;            /* a failure is no error: it is a condition */
};
extern struct shell shell;

void complain(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* The same, and the command that runs ends here. A script does too. */
void fail(const char *format, ...) __attribute__((format(printf, 1, 2)));
int builtin_set(int argc, char **argv);
char *option_letters(void);                 /* $- */
void shell_exit(int status) __attribute__((noreturn));

#endif /* SH_H */

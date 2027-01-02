# Programs

The small programs for files and text are in `src/userspace/coreutils/`. `help` lists everything in `/bin`, and each of them explains itself with `--help`.

They follow POSIX, with the options of GNU that people use. Options can be combined and come after the files: `ls -lA`, `ls /tmp -l` and `ls --long --almost-all` all work. A wrong option is an error that says what is wrong.

| For | Programs |
|---|---|
| Files | `ls` `cp` `mv` `ln` `rm` `mkdir` `rmdir` `mkfifo` `mknod` `touch` `chmod` `chown` `chgrp` `readlink` `realpath` `mktemp` `cmp` `diff` `find` `stat` `du` |
| Text | `cat` `od` `head` `tail` `grep` `sed` `sort` `uniq` `cut` `tr` `wc` `tee` `seq` `basename` `dirname` `sha256sum` |
| Looking at text | `less`, in `src/userspace/less/`. Its key `h` lists the others |
| Running others | `expr` `env` `nohup` `timeout` `time` `xargs` `kill` `sleep` `which` |
| The system | `ps` `df` `free` `mount` `umount` `sync` `date` `uptime` `uname` `tty` `stty` `lscpu` `lsusb` `lsmod` `insmod` `rmmod` `modinfo` `dmesg` `poweroff` |

Accounts have [programs of their own](accounts.md).

## Writing one

Every `.c` file whose name is not that of a library becomes a program. What several of them need is in `util.c`, `files.c` (copying and removing), `mode.c` (permissions), `owner.c`, `when.c` (times and durations) and `compare.c` (the differences of two sequences).

Options are a table, which `args.h` of the libc reads:

```c
static bool all;
static long width = 80;

static const struct arg_option options[] = {
    ARG_FLAG('a', "all", &all, "also names that start with a dot"),
    ARG_NUMBER('w', "width", &width, "COLUMNS", "how wide the screen is"),
    ARG_END
};

static const struct arg_program program = {
    .name = "list", .operands = "[file...]", .summary = "List files.", .options = options,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);

    for (int i = 0; i < count; i++)
        show(argv[i]);
    return cu_finish("list", 0, 1);
}
```

`args_parse` sets the variables, and leaves only the operands in `argv`. It also prints `--help`, checks how many operands there are, and ends the program if something is wrong. Besides flags and numbers there are `ARG_STRING`, `ARG_CHOICE`, where the last one of several options counts, and `ARG_CALL`, for an option that can come several times. `ARG_SHORT` is an option without an argument that is short for one of those. For a program that runs another one, such as `xargs`, `.command` leaves the options of that one alone.

`cu_finish` writes what was printed, and makes a full disk an error.

## Regular expressions

`regcomp` and `regexec` are in `regex_compile.c` and `regex_match.c` of the libc. An expression becomes a small program, and all ways to match are followed at the same time. So no expression can take forever, which is possible with implementations that try one way after the other. Only references such as `\1` need that.

## Tests

`make tool-cases` runs each script in `tests/tool_cases.txt` with the programs of GNU and with ours, which have to print the same. It does so twice: on the build machine, with the sanitizers of the compiler, and in Fr OS. A new option gets a line there.

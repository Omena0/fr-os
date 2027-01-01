# Shell

`/bin/sh` is the shell of Fr OS, in `src/userspace/sh/`. It is an ordinary program, which [Fr Init](init-system.md) starts on the console. It follows POSIX, with what people miss most from zsh and bash.

```
sh [-aefilnuvxC] [-o OPTION] [FILE [ARGUMENT]...]
sh -c COMMANDS [NAME [ARGUMENT]...]
```

A `-` ahead of its name, or `-l`, makes it a login shell: it runs `/etc/profile` and `~/.profile` first. One that somebody types at runs `$ENV`, or `~/.shrc`.

## The language

| | |
|---|---|
| Lists | `a; b`, `a && b`, `a \|\| b`, `a &`, `! a` |
| Pipelines | `a \| b`, and `a \|& b` with the errors |
| Redirection | `<` `>` `>>` `>\|` `<>` `2>` `2>&1` `>&-` `&>` `&>>`, here-documents (`<<`, `<<-`) and `<<<` |
| Compound commands | `if`, `for`, `while`, `until`, `case` (with `;&`), `{ }`, `( )`, `[[ ]]`, `(( ))` |
| Functions | `f() { ...; }` and `function f { ...; }`, with `local` |
| Parameters | `$x`, `${x:-a}` `${x:=a}` `${x:?a}` `${x:+a}`, `${#x}`, `${x#a}` `${x##a}` `${x%a}` `${x%%a}`, `${x/a/b}` `${x//a/b}`, `${x:1:2}`, `${x^^}` `${x,,}`, `${!x}` |
| Special ones | `$?` `$$` `$!` `$#` `$@` `$*` `$-` `$0`, `$RANDOM` `$SECONDS` `$LINENO` |
| Substitution | `$(command)`, `` `command` ``, `$((1 + 2))` with the operators of C and `**` |
| Words | `"..."`, `'...'`, `$'\n'`, `~`, `~user`, `{a,b}`, `{1..9}`, `*` `?` `[a-z]` |

Builtins: `.` `:` `[` `alias` `bg` `break` `cd` `command` `continue` `echo` `eval` `exec` `exit` `export` `false` `fg` `functions` `getopts` `history` `jobs` `kill` `local` `printf` `pwd` `read` `readonly` `return` `set` `shift` `source` `test` `trap` `true` `type` `unalias` `unset` `wait`.

Options for `set`: `-a` `-C` `-e` `-f` `-n` `-u` `-v` `-x` and `-o pipefail`.

Missing: arrays, `=~`, `<(command)`, `select`, `fc`, `hash`, and the builtins `umask`, `ulimit` and `times`, for which the kernel has to do something first.

## Typing

| Key | |
|---|---|
| Tab | Completes commands, files and, after a `$`, exported variables. A second Tab lists what is possible |
| Up, Down, `^P`, `^N` | Earlier lines |
| `^R` | Search them while you type. `^R` again goes further back |
| Right or End at the end of the line | Takes the suggestion, which is the grey text. Ctrl and Right takes a word of it |
| `^A` `^E` `^B` `^F`, Ctrl and arrows | Move |
| `^W` `^U` `^K`, Alt and `d` | Delete a word, everything before or after the cursor, or the next word. `^Y` puts it back |
| `^C` | Forget the line, or end what runs |
| `^D` | End the shell, in an empty line |
| `^L` | Clear the screen |

Commands are green, or red if there is no such command. The name of a directory alone goes there. If the output of a program does not end with a newline, a `%` in inverse colours marks it.

Lines are kept in `$HISTFILE`, which is `~/.sh_history`. One that starts with a space is not.

`$PS1` is the prompt, and `$PS2` the one of a line that goes on. Variables in them are expanded, and then these:

| | | | |
|---|---|---|---|
| `%n` | user | `%F{red}` `%F{12}` `%f` | colour of the text |
| `%m` | machine | `%K{blue}` `%k` | colour behind it |
| `%~` `%d` `%1~` | directory: with `~`, in full, only the last part | `%B` `%b` | bold |
| `%#` | `#` for root, `$` for others | `%U` `%u` | underlined |
| `%?` | status of the last command | `%T` `%*` | time, with seconds |

## Jobs

A pipeline is a job, and a process group of its own. The terminal has one group in the foreground, which gets `^C` and `^Z`. The shell puts a job there while it waits for it, and takes the terminal back afterwards.

`^Z` stops a job, `fg` and `bg` continue it, and `command &` starts it in the background. They take `%1`, `%+`, `%-` or `%name`. The end of a job in the background is reported before the next prompt.

The line editor needs raw mode, so the shell switches to that only while it reads a line. Programs start with the usual modes. When one is killed or fails, the shell restores the modes from before; one that ends well may have changed them on purpose, as `stty` does. `fg` gives a job its own modes back.

After a `^C`, everything that belongs to the command ends, also a loop around the program.

## How it works

| File | |
|---|---|
| `parse.c` | Text to a tree of commands. It asks for more text when a command is not complete |
| `expand.c` | Words to arguments, when the command runs |
| `run.c` | Walks over the tree; redirection, programs, functions |
| `jobs.c` | Processes, and who has the terminal |
| `traps.c` | Signals. A handler only notes them, and the commands run later |
| `vars.c`, `arith.c`, `cond.c`, `builtins.c` | Variables and aliases, `$(( ))`, `test` and `[[ ]]`, the builtins |
| `terminal.c`, `edit.c`, `history.c`, `complete.c` | Prompt and colours, the line editor, its history, and the Tab key |

The parser keeps words as they were typed, with their quotes. What is in them is only known when the command runs: `x=a; echo $x` is one line, and read before the first part of it runs.

While a word is expanded, it is a pattern in which a backslash is ahead of everything that was quoted. That way, `"*"` and `*` stay different until files are searched, and nothing else has to remember the quotes.

`break`, `return`, `exit`, `^C` and errors leave several levels of the tree at once. They set `shell.unwind`, and everything that runs more than one command looks at it in between.

## Tests

`make shell-cases` runs the scripts in `tests/shell_cases.txt` with this shell and with bash, and compares what they print and their status. It does that on the host, where the shell is built with the sanitizers of gcc, and then in Fr OS. To add one, write another paragraph.

`make shell-smoke` types at the prompt over the serial port: keys, jobs, and programs that take over the terminal.

## Related Documents

- [init-system.md](init-system.md)
- [process-model.md](process-model.md)
- [ipc/signals.md](../ipc/signals.md)
- [ipc/pipes.md](../ipc/pipes.md)

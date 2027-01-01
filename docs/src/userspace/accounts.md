# Accounts

Who can use the system, and how somebody becomes one of them. What a user may then do is in [user-group-model.md](../security/user-group-model.md).

## Files

| File | A line for each | |
|---|---|---|
| `/etc/passwd` | user | `name:x:number:group:full name:home:shell`. Everybody can read it |
| `/etc/shadow` | user | `name:hash:day of the last change:...`. Only root can read it |
| `/etc/group` | group | `name:x:number:user,user` |
| `/etc/autologin` | | The user who is logged in after the start |

The formats are those of Linux. The hash is the SHA-512 one of `crypt` (`$6$`), so one from another system works too. An empty one means that there is no password, and with a `!` or `*` nobody can log in.

They come from `filesystem/etc/`. There are two users, `root` and `user`, and **neither has a password**. Set them with `passwd`. They stay until `make` builds the image again.

## Logging in

[Fr Init](init-system.md) runs `login` on the console. After the start that is for the user in `/etc/autologin`, without a question; remove the file, or boot with `AUTOLOGIN=` on the kernel command line, to be asked. `AUTOLOGIN=user` chooses somebody else. When the session ends, with `exit` or `^D`, it asks who is next.

`login` gives the terminal to the user, takes on their user and groups, goes to the home directory and becomes their shell. A name that does not exist gets the same question and the same answer as a wrong password.

## Programs

| | |
|---|---|
| `su [-] [user]` | Become somebody else, or root. `-` is like a login. `su -c 'command' user` runs one command |
| `passwd [user]` | Change a password. Root also has `-d` to take it away, `-l` to lock it and `-u` to unlock it |
| `useradd name`, `userdel [-r] name` | Add a user with a group and a home directory, and remove one |
| `id`, `whoami` | Who one is |
| `chown`, `chgrp`, `chmod`, `umask` | Who files belong to, and what others may do with them |

`su` and `passwd` have the set-user-ID bit, so that they can read `/etc/shadow`.

They are in `src/userspace/accounts/`. `account.c` there has what they share: the password question, becoming a user, and changing a file so that nobody sees half of it. It writes `/etc/passwd+` and renames that, which also keeps two programs from doing it at once.

## In the image

The files in the source tree belong to whoever checked it out. `tools/permissions.txt` lists those that are not simply root's in the image.

With `FS_BUS=9p` the root is a directory of the host, and has its owners and permissions. Then `su` and `passwd` only work for root.

## Tests

`make accounts` runs `tests/accounts.py`: sessions of several users on the console, wrong passwords, and what a user must not be able to do.

#!/usr/bin/env python3
"""accounts.py - users, at the console: logging in, passwords, and what each of them may do.

    FS_IMAGE=build/fs.img python3 tests/accounts.py build/os.img
"""
import os
import shutil
import sys

import boot_smoke as boot
from shell_smoke import CTRL_C, CTRL_D, Failure, Guest, PROMPT

SECRET = "correct horse"


def need(condition, what):
    if not condition:
        raise Failure(what)


def log_out(guest):
    guest.send("exit\n")
    guest.expect("fr-os login: ")


def log_in(guest, name, password=None):
    guest.send(name + "\n")
    if password is not None:
        guest.expect("Password: ")
        guest.send(password + "\n")
    return guest.expect("\n" + PROMPT)


def set_password(guest, command, *answers):
    """Run passwd. `answers` are pairs: what it asks, and what to type."""
    guest.send(command + "\n")
    for question, answer in answers:
        guest.expect(question)
        guest.send(answer + "\n")
    return guest.expect("\n" + PROMPT)


def sessions(guest):
    """Who is logged in, and where the session starts."""
    guest.command("id", "uid=0(root) gid=0(root) groups=0(root)\n")
    guest.command("echo $HOME $USER; pwd", "\n/root root\n/root\n")
    log_out(guest)
    guest.send("\n")
    guest.expect("fr-os login: ")
    guest.send(CTRL_C)                      # does not end it
    log_in(guest, "user")
    guest.command("id", "uid=1000(user) gid=1000(user) groups=1000(user),10(wheel),100(users)\n")
    guest.command("echo $HOME $USER $SHELL; pwd", "\n/home/user user /bin/sh\n/home/user\n")
    guest.command("ls -l /dev/console", "crw--w---- ")
    guest.command("whoami >/dev/tty", "\nuser\n")


def limits(guest):
    """What somebody who is not root cannot do."""
    for command, why in (
            ("cat /etc/shadow", "Permission denied"),
            ("echo x >>/etc/passwd", "ermission denied"),
            ("ls /root", "Permission denied"),
            ("rm -f /bin/sh", "Permission denied"),
            ("chmod 777 /etc", "Operation not permitted"),
            ("chown user /etc/passwd", "Operation not permitted"),
            ("kill -9 1", "ot permitted"),
            ("mount -t ramfs none /tmp", "ot permitted"),
            ("poweroff", "ot permitted"),
            ("useradd eve", "Permission denied"),
            ("passwd root", "only root can"),
            ("passwd -d", "only root can"),
            ("login -f root", "only root can")):
        guest.command(command, why)
    guest.command("echo mine >file; cat file; rm file", "\nmine\n")
    guest.command("sh -c 'kill -9 $$'; echo $?", "\n137\n")


def passwords(guest):
    """Changing them, and typing wrong ones."""
    out = set_password(guest, "passwd", ("New password: ", SECRET), ("Again: ", SECRET))
    need("Changed." in out and SECRET not in out, f"passwd printed {out!r}")
    set_password(guest, "passwd", ("Current password: ", SECRET), ("New password: ", "abcd"),
                 ("Again: ", "abce"))
    guest.command("echo $?", "\n1\n")
    set_password(guest, "passwd", ("Current password: ", "wrong"))
    guest.command("echo $?", "\n1\n")
    log_out(guest)
    for name, password in ("user", "wrong"), ("nobody-here", SECRET):
        guest.send(name + "\n")
        guest.expect("Password: ")
        guest.send(password + "\n")
        guest.expect("Login incorrect")
        guest.expect("fr-os login: ")
    log_in(guest, "user", SECRET)
    guest.command("whoami", "\nuser\n")


def becoming_root(guest):
    """su, with and without the password."""
    guest.command("su -c 'id -u; passwd -l root'", "\n0\n", "Changed.")
    guest.send("su\n")
    guest.expect("Password: ")
    guest.send("\n")
    guest.expect("incorrect password")
    guest.expect("\n" + PROMPT)
    log_out(guest)
    guest.send("root\n")
    guest.expect("Password: ")
    guest.send("\n")
    guest.expect("Login incorrect")


def second_boot(guest):
    """The passwords are still there, and root can repair them."""
    guest.command("head -n 1 /etc/shadow")
    guest.command("passwd -u root", "no password to unlock")   # that would let everybody in
    guest.command("passwd -d root", "Changed.")
    guest.command("su user -c 'cd; pwd; whoami'", "\n/home/user\nuser\n")
    guest.command("useradd -G users,disk -c 'Alice A' alice; id alice",
                  "uid=1001(alice) gid=1001(alice) groups=1001(alice),6(disk),100(users)\n")
    guest.command("ls -ld /home/alice", "drwx------  2 alice alice ")
    guest.command("useradd alice", "exists already")
    set_password(guest, "passwd alice", ("New password: ", "a"), ("Again: ", "a"))
    guest.command("ls /etc/*+ 2>&1", "No such file")
    guest.command("umask; touch /tmp/rootfile; ls -l /tmp/rootfile", "\n0022\n", "-rw-r--r--")

    guest.send("su - alice\n")
    guest.expect("\nalice@fr-os:~$ ")       # without the variables of root, and so PS1
    guest.send("PS1='" + PROMPT + "'\n")
    guest.expect("\n" + PROMPT)
    guest.command("echo $HOME $PATH; pwd", "\n/home/alice /bin:/usr/bin\n/home/alice\n")
    guest.command("rm -f /tmp/rootfile; ls /tmp/rootfile", "ot permitted", "\n/tmp/rootfile\n")
    guest.command("cat | cat >copy &")      # a job, in a session with two users
    guest.command("chmod 711 .; ls -ld .", "drwx--x--x")
    guest.send(CTRL_D)
    guest.expect("\n" + PROMPT)
    guest.command("whoami", "\nroot\n")
    guest.command("userdel -r alice; id alice; ls /home", "no such user", "\nuser\n")
    guest.command("cat /etc/group | tail -n 2", "users:x:100:user\nuser:x:1000:\n")


def boot_and_run(image, scratch, cases):
    guest = Guest(image, scratch, FS_IMAGE=os.path.join(scratch, "fs.img"))
    try:
        guest.connect()
        guest.wait_for_shell()
        for case in cases:
            case(guest)
            print(f"accounts: {case.__name__} ok", flush=True)
    finally:
        guest.close()


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"accounts: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"accounts-{os.getpid()}")
    os.makedirs(scratch)
    shutil.copyfile(os.environ.get("FS_IMAGE", "build/fs.img"), os.path.join(scratch, "fs.img"))
    try:
        boot_and_run(image, scratch, (sessions, limits, passwords, becoming_root))
        boot_and_run(image, scratch, (second_boot,))
    except (Failure, OSError) as exc:
        print(f"accounts: FAIL -- {exc}", flush=True)
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

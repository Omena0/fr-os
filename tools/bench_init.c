/*
 * bench_init.c - the first process of the Linux that tools/bench.py compares Fr OS with.
 *
 * It makes what /bench needs, runs it with the arguments that are on the kernel command line
 * after "--", and turns the machine off.
 */
#include <stdio.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void mount_at(const char *source, const char *target, const char *type)
{
    mkdir(target, 0755);
    if (mount(source, target, type, 0, NULL))
        perror(target);
}

int main(int argc, char **argv)
{
    (void)argc;
    mount_at("proc", "/proc", "proc");
    mount_at("dev", "/dev", "devtmpfs");
    mount_at("tmp", "/tmp", "tmpfs");
    mount_at("/dev/vda", "/disk", "ext4");
    pid_t pid = fork();
    if (!pid) {
        argv[0] = "bench";
        execv("/bench", argv);
        perror("/bench");
        _exit(1);
    }
    waitpid(pid, NULL, 0);
    puts("bench: finished");
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
    return 0;
}

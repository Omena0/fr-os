/*
 * sys/wait.h - waiting for child processes.
 */
#ifndef _SYS_WAIT_H
#define _SYS_WAIT_H

#include <sys/types.h>
#include <uapi/wait.h>

struct siginfo_t;                /* <signal.h> */

typedef int idtype_t;            /* P_ALL, P_PID or P_PGID */
typedef unsigned int id_t;

extern pid_t wait(int *wstatus);
extern pid_t waitpid(pid_t pid, int *wstatus, int options);
extern pid_t wait4(pid_t pid, int *wstatus, int options, void *rusage);
extern int   waitid(idtype_t idtype, id_t id, struct siginfo_t *infop,
                    int options);

#define WIFEXITED(wstatus)   (((wstatus) & 0xFF) == 0)
#define WEXITSTATUS(wstatus)  (((wstatus) & 0xFF00) >> 8)
#define WIFSIGNALED(wstatus)  (((wstatus) & 0x7F) > 0 && ((wstatus) & 0x7F) < 0x7F)
#define WTERMSIG(wstatus)     ((wstatus) & 0x7F)
#define WIFSTOPPED(wstatus)   (((wstatus) & 0xFF) == 0x7F)
#define WSTOPSIG(wstatus)     (((wstatus) >> 8) & 0xFF)
#define WIFCONTINUED(wstatus) ((wstatus) == 0xFFFF)

#endif /* _SYS_WAIT_H */

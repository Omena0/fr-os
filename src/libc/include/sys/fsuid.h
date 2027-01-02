/*
 * sys/fsuid.h - who the process is for files, besides who it is for everything else.
 */
#ifndef SYS_FSUID_H
#define SYS_FSUID_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* They return the id of before, also when they have changed nothing. setfsuid(-1) asks for it. */
int setfsuid(uid_t uid);
int setfsgid(gid_t gid);

#ifdef __cplusplus
}
#endif

#endif /* SYS_FSUID_H */

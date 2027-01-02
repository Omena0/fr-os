/* pwd.h - the users of the system, from /etc/passwd. */
#ifndef PWD_H
#define PWD_H

#include <sys/types.h>

struct passwd {
    char *pw_name;
    char *pw_passwd;
    uid_t pw_uid;
    gid_t pw_gid;
    char *pw_gecos;
    char *pw_dir;
    char *pw_shell;
};

/* These return memory that the next call uses again, or NULL if there is no such user. */
struct passwd *getpwnam(const char *name);
struct passwd *getpwuid(uid_t uid);

/* The same with your own memory: `text` is for the strings. *result is `to`, or NULL. They return
 * an error number, which is ERANGE if `size` is too small. */
int getpwnam_r(const char *name, struct passwd *to, char *text, size_t size,
               struct passwd **result);
int getpwuid_r(uid_t uid, struct passwd *to, char *text, size_t size, struct passwd **result);

struct passwd *getpwent(void);      /* one after the other */
void setpwent(void);
void endpwent(void);

#endif /* PWD_H */

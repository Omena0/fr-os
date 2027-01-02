/* grp.h - the groups of users, from /etc/group. */
#ifndef GRP_H
#define GRP_H

#include <sys/types.h>

struct group {
    char *gr_name;
    char *gr_passwd;
    gid_t gr_gid;
    char **gr_mem;              /* names of its users, and NULL at the end. Those who have
                                 * it in /etc/passwd do not have to be there */
};

/* These return memory that the next call uses again, or NULL if there is no such group. */
struct group *getgrnam(const char *name);
struct group *getgrgid(gid_t gid);

/* The same with your own memory, as getpwnam_r() in pwd.h. */
int getgrnam_r(const char *name, struct group *to, char *text, size_t size,
               struct group **result);
int getgrgid_r(gid_t gid, struct group *to, char *text, size_t size, struct group **result);

struct group *getgrent(void);   /* one after the other */
void setgrent(void);
void endgrent(void);

/* The groups of a user, with `group` as the first one. *count is how many fit into the list,
 * and then how many there are. Returns -1 if that is more. */
int getgrouplist(const char *user, gid_t group, gid_t *list, int *count);

/* For root: the groups of this process, all of them or those of a user. */
int setgroups(size_t count, const gid_t *list);
int initgroups(const char *user, gid_t group);

#endif /* GRP_H */

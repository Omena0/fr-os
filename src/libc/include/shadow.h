/* shadow.h - the hashes of passwords in /etc/shadow, which only root can read. */
#ifndef SHADOW_H
#define SHADOW_H

struct spwd {
    char *sp_namp;
    char *sp_pwdp;              /* for crypt(). Empty: no password; with ! or *: none works */
    long sp_lstchg;             /* days since 1970 of the last change; -1 for an empty field */
    long sp_min, sp_max;        /* days until it may be, and has to be changed again */
    long sp_warn, sp_inact;
    long sp_expire;             /* day on which the account ends */
    unsigned long sp_flag;
};

/* Returns memory that the next call uses again, or NULL. */
struct spwd *getspnam(const char *name);

#endif /* SHADOW_H */

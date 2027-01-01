/* crypt.h - hashes of passwords. */
#ifndef CRYPT_H
#define CRYPT_H

#include <stddef.h>

/* The hash of a password. `setting` is another hash, to compare them, or the start of one,
 * which says how: "$6$SALT$" is SHA-512, and the only one here. Returns memory that the next
 * call uses again, or NULL with errno. */
char *crypt(const char *password, const char *setting);

/* A setting with a new salt, for the method `prefix`, which can be NULL for the best one.
 * `rounds` is how much work it is, or 0 for the usual. The salt comes from the `size` bytes
 * at `random`, of which it takes up to 12, or is a random one with NULL. */
char *crypt_gensalt(const char *prefix, unsigned long rounds, const char *random, int size);

#endif /* CRYPT_H */

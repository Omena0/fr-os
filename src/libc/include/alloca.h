/* alloca.h - memory on the stack, until the function returns. */
#ifndef ALLOCA_H
#define ALLOCA_H

#include <stddef.h>

#define alloca(size) __builtin_alloca(size)

#endif /* ALLOCA_H */

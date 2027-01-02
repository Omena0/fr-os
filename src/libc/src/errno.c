/* errno.c - the last error, of which every thread has its own. */
#include <errno.h>

__thread int __errno;

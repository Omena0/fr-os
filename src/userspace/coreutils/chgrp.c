/*
 * chgrp.c - give files to another group: chgrp [-R] [-h] group file...
 *
 * The options are those of chown.
 */
#include "util.h"

int main(int argc, char **argv)
{
    return cu_change_owner("chgrp", true, argc, argv);
}

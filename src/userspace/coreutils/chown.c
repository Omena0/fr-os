/*
 * chown.c - give files to another user: chown [-R] [-h] [user][:group] file...
 *
 *   -R  also everything in directories
 *   -h  a symbolic link itself, and not what it leads to
 */
#include "util.h"

int main(int argc, char **argv)
{
    return cu_change_owner("chown", false, argc, argv);
}

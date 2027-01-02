/*
 * sysconf.c - questions about the limits of the system.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <unistd.h>

static long processors(void)
{
    FILE *file = fopen("/proc/stat", "re");
    char line[256];
    long count = 0;
    unsigned cpu;

    while (file && fgets(line, sizeof(line), file))
        count += sscanf(line, "cpu%u", &cpu) == 1 && line[3] != ' ';
    if (file)
        fclose(file);
    return count ? count : 1;
}

static long limit(int resource)
{
    struct rlimit r;

    return getrlimit(resource, &r) < 0 || r.rlim_cur > LONG_MAX ? -1 : (long)r.rlim_cur;
}

static long pages(int name)
{
    struct sysinfo info;

    if (sysinfo(&info) < 0)
        return -1;
    return (long)((name == _SC_PHYS_PAGES ? info.totalram : info.freeram) * info.mem_unit /
                  (unsigned long)getpagesize());
}

long sysconf(int name)
{
    switch (name) {
    case _SC_PAGESIZE:          return getpagesize();
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF:  return processors();
    case _SC_PHYS_PAGES:
    case _SC_AVPHYS_PAGES:      return pages(name);
    case _SC_CHILD_MAX:         return limit(RLIMIT_NPROC);
    case _SC_OPEN_MAX:          return limit(RLIMIT_NOFILE);
    case _SC_PID_MAX:           return 32768;
    case _SC_CLK_TCK:           return 100;
    case _SC_HOST_NAME_MAX:     return UTS_FIELD_LEN - 1;
    case _SC_LOGIN_NAME_MAX:    return LOGIN_NAME_MAX;
    case _SC_TTY_NAME_MAX:      return TTY_NAME_MAX;
    case _SC_ARG_MAX:           return ARG_MAX;
    case _SC_NGROUPS_MAX:       return NGROUPS_MAX;
    case _SC_LINE_MAX:          return LINE_MAX;
    case _SC_IOV_MAX:           return IOV_MAX;
    case _SC_SYMLOOP_MAX:       return SYMLOOP_MAX;
    case _SC_GETPW_R_SIZE_MAX:
    case _SC_GETGR_R_SIZE_MAX:  return 1024;
    case _SC_THREAD_STACK_MIN:  return 16384;
    case _SC_ATEXIT_MAX:        return 32;
    case _SC_BC_BASE_MAX:       return 99;
    case _SC_BC_DIM_MAX:        return 2048;
    case _SC_BC_SCALE_MAX:      return 99;
    case _SC_BC_STRING_MAX:     return 1000;
    case _SC_COLL_WEIGHTS_MAX:  return 2;
    case _SC_EXPR_NEST_MAX:     return 32;
    case _SC_RE_DUP_MAX:        return RE_DUP_MAX;
    case _SC_VERSION:
    case _SC_2_VERSION:
    case _SC_THREADS:
    case _SC_MAPPED_FILES:
    case _SC_FSYNC:
    case _SC_MONOTONIC_CLOCK:
    case _SC_TIMERS:
    case _SC_REALTIME_SIGNALS:  return 200809L;
    case _SC_JOB_CONTROL:
    case _SC_SAVED_IDS:
    case _SC_REGEXP:
    case _SC_SHELL:             return 1;
    default:
        errno = EINVAL;
        return -1;
    }
}

/* The same everywhere, as far as programs are concerned. */
static long path_limit(int name)
{
    switch (name) {
    case _PC_LINK_MAX:          return 65000;
    case _PC_MAX_CANON:         return MAX_CANON;
    case _PC_MAX_INPUT:         return MAX_INPUT;
    case _PC_NAME_MAX:          return NAME_MAX;
    case _PC_PATH_MAX:          return PATH_MAX;
    case _PC_PIPE_BUF:          return PIPE_BUF;
    case _PC_SYMLINK_MAX:       return PATH_MAX - 1;
    case _PC_CHOWN_RESTRICTED:
    case _PC_NO_TRUNC:          return 1;
    case _PC_VDISABLE:          return 0;
    default:
        errno = EINVAL;
        return -1;
    }
}

long pathconf(const char *path, int name)
{
    struct stat st;

    return stat(path, &st) < 0 ? -1 : path_limit(name);
}

long fpathconf(int fd, int name)
{
    struct stat st;

    return fstat(fd, &st) < 0 ? -1 : path_limit(name);
}

size_t confstr(int name, char *buf, size_t size)
{
    static const char path[] = "/bin";

    if (name != _CS_PATH) {
        errno = EINVAL;
        return 0;
    }
    if (buf && size)
        strlcpy(buf, path, size);
    return sizeof(path);
}

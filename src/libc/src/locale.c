/*
 * locale.c - the one locale there is. See locale.h.
 */
#include <errno.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>

static bool is_known(const char *name)
{
    const char *encoding = strchr(name, '.');

    if (!*name || !strcmp(name, "C") || !strcmp(name, "POSIX"))
        return true;
    return encoding && encoding - name == 1 && *name == 'C' &&
           (!strcasecmp(encoding, ".UTF-8") || !strcasecmp(encoding, ".UTF8"));
}

char *setlocale(int category, const char *name)
{
    if (category < 0 || category > LC_ALL || (name && !is_known(name)))
        return NULL;
    return "C.UTF-8";
}

struct lconv *localeconv(void)
{
    static struct lconv c = {
        ".", "", "", "", "", "", "", "", "", "",
        CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
        CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
    };

    return &c;
}

static const struct __locale { char unused; } only;

locale_t newlocale(int mask, const char *name, locale_t base)
{
    (void)mask, (void)base;
    if (is_known(name))
        return &only;
    errno = ENOENT;
    return NULL;
}

locale_t duplocale(locale_t locale)
{
    return locale;
}

void freelocale(locale_t locale)
{
    (void)locale;
}

locale_t uselocale(locale_t locale)
{
    (void)locale;
    return LC_GLOBAL_LOCALE;
}

char *nl_langinfo(nl_item item)
{
    static const char *const texts[] = {
        [CODESET] = "UTF-8", [D_T_FMT] = "%a %b %e %H:%M:%S %Y", [D_FMT] = "%m/%d/%y",
        [T_FMT] = "%H:%M:%S", [T_FMT_AMPM] = "%I:%M:%S %p", [AM_STR] = "AM", [PM_STR] = "PM",
        [RADIXCHAR] = ".", [YESEXPR] = "^[yY]", [NOEXPR] = "^[nN]", [CRNCYSTR] = "-",
        [DAY_1] = "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
        [ABDAY_1] = "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat",
        [MON_1] = "January", "February", "March", "April", "May", "June", "July", "August",
        "September", "October", "November", "December",
        [ABMON_1] = "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov",
        "Dec",
    };

    if (item < 0 || item >= (nl_item)(sizeof(texts) / sizeof(*texts)) || !texts[item])
        return "";
    return (char *)texts[item];
}

char *nl_langinfo_l(nl_item item, locale_t locale)
{
    (void)locale;
    return nl_langinfo(item);
}

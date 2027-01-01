/*
 * params.c - the parameters of modules.
 */
#include <cmdline.h>
#include <klog.h>
#include <kstring.h>
#include <module.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("module");

#define NAME_MAX_LEN  64
#define VALUE_MAX_LEN 256

static int parse_bool(const char *s, bool *out)
{
    static const char *const words[] = { "0", "1", "n", "y", "no", "yes", "off", "on" };

    for (size_t i = 0; i < ARRAY_SIZE(words); i++)
        if (!strcmp(s, words[i])) {
            *out = i % 2;
            return 0;
        }
    return -EINVAL;
}

/* A number between `min` and `max`, decimal or with 0x in front. */
static int parse_number(const char *s, s64 min, s64 max, s64 *out)
{
    bool negative = *s == '-';
    unsigned long long n;
    size_t length;

    s += negative;
    length = strlen(s);
    if (!length || kstrtoull(s, &n, 0) != length || n > (unsigned long long)max + 1)
        return -EINVAL;
    *out = negative ? -(s64)n : (s64)n;
    return *out >= min && *out <= max ? 0 : -EINVAL;
}

static int set_param(const struct module_param *p, const char *value, bool has_value)
{
    s64 number;
    int rc = 0;

    switch (p->type) {
    case PARAM_BOOL:
        if (!has_value)                 /* the name alone switches it on */
            value = "1";
        return parse_bool(value, p->value);
    case PARAM_INT:
        rc = parse_number(value, -0x80000000LL, 0x7FFFFFFF, &number);
        if (rc == 0)
            *(s32 *)p->value = (s32)number;
        return rc;
    case PARAM_UINT:
        rc = parse_number(value, 0, 0xFFFFFFFFLL, &number);
        if (rc == 0)
            *(u32 *)p->value = (u32)number;
        return rc;
    case PARAM_STRING:
        if (!has_value || strlen(value) >= p->size)
            return -EINVAL;
        strlcpy(p->value, value, p->size);
        return 0;
    }
    return -EINVAL;
}

int module_params_parse(const struct module_param *params, size_t count, const char *text)
{
    char name[NAME_MAX_LEN], value[VALUE_MAX_LEN];
    bool has_value;

    while (cmdline_next(&text, name, sizeof(name), value, sizeof(value), &has_value)) {
        int rc = -ENOENT;

        for (size_t i = 0; i < count; i++)
            if (!strcmp(params[i].name, name))
                rc = set_param(&params[i], value, has_value);
        if (rc < 0) {
            klog(KLOG_ERROR, "parameter %s: %s", name,
                 rc == -ENOENT ? "there is none with this name" : "the value is not valid");
            return rc;
        }
    }
    return 0;
}

void module_params_boot(const struct module_param *params, size_t count)
{
    const char *text = boot_cmdline();
    char name[NAME_MAX_LEN], value[VALUE_MAX_LEN];
    bool has_value;

    while (cmdline_next(&text, name, sizeof(name), value, sizeof(value), &has_value)) {
        char *dot = strchr(name, '.');

        if (!dot)
            continue;
        *dot = '\0';
        for (size_t i = 0; i < count; i++)
            if (!strcmp(params[i].module, name) && !strcmp(params[i].name, dot + 1) &&
                set_param(&params[i], value, has_value) < 0)
                klog(KLOG_ERROR, "%s.%s: the value is not valid", name, dot + 1);
    }
}

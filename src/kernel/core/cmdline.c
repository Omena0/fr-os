/*
 * cmdline.c - splitting `key=value` words.
 */
#include <cmdline.h>

static bool is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\n';
}

static void add(char *buf, size_t size, size_t *len, char c)
{
    if (*len + 1 < size)
        buf[(*len)++] = c;
}

bool cmdline_next(const char **text, char *key, size_t key_size, char *value,
                  size_t value_size, bool *has_value)
{
    const char *p = *text;
    size_t key_len = 0, value_len = 0;
    bool quoted = false;

    while (is_blank(*p))
        p++;
    if (!*p)
        return false;
    for (; *p && *p != '=' && !is_blank(*p); p++)
        add(key, key_size, &key_len, *p);
    *has_value = *p == '=';
    if (*has_value)
        for (p++; *p && (quoted || !is_blank(*p)); p++) {
            if (*p == '"') {
                quoted = !quoted;
                continue;
            }
            if (quoted && *p == '\\' && p[1])
                p++;
            add(value, value_size, &value_len, *p);
        }
    key[key_len] = '\0';
    value[value_len] = '\0';
    *text = p;
    return true;
}

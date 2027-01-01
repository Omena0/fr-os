/*
 * mode.c - permissions as people write them: 755, u+x or go-w,a+r.
 */
#include "util.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define ALL     00777

/* The letters ahead of the operator, as a mask of permissions. */
static mode_t parse_who(const char **text)
{
    mode_t who = 0;

    for (;; ++*text) {
        switch (**text) {
        case 'u': who |= S_ISUID | 0700; break;
        case 'g': who |= S_ISGID | 0070; break;
        case 'o': who |= 0007; break;
        case 'a': who |= S_ISUID | S_ISGID | ALL; break;
        default:  return who;
        }
    }
}

/* Of u, g and o, one alone: what it has now, for everybody. */
static mode_t copy_of(char who, mode_t mode)
{
    unsigned bits = mode >> (who == 'u' ? 6 : who == 'g' ? 3 : 0) & 7;

    return bits * 0111;
}

static bool parse_permissions(const char **text, mode_t mode, bool is_directory, mode_t *bits)
{
    *bits = 0;
    if (**text == 'u' || **text == 'g' || **text == 'o') {
        *bits = copy_of(*(*text)++, mode);
        return true;
    }
    for (;; ++*text) {
        switch (**text) {
        case 'r': *bits |= 0444; break;
        case 'w': *bits |= 0222; break;
        case 'x': *bits |= 0111; break;
        case 'X': *bits |= is_directory || (mode & 0111) ? 0111 : 0; break;
        case 's': *bits |= S_ISUID | S_ISGID; break;
        case 't': *bits |= S_ISVTX; break;
        default:  return **text == '\0' || strchr(",+-=", **text);
        }
    }
}

bool cu_parse_mode(const char *text, mode_t old, bool is_directory, mode_t mask, mode_t *mode)
{
    *mode = old & 07777;
    if (*text >= '0' && *text <= '7') {
        char *end;

        *mode = (mode_t)strtoul(text, &end, 8);
        /* Without that digit, a directory keeps the bits that only are about its files. */
        if (is_directory && end - text < 4)
            *mode |= old & (S_ISUID | S_ISGID);
        return !*end && *mode <= 07777;
    }
    do {
        mode_t who = parse_who(&text), allowed = who ? who | S_ISVTX : 07777 & ~mask;

        if (!*text || !strchr("+-=", *text))
            return false;
        while (*text && strchr("+-=", *text)) {
            char operator = *text++;
            mode_t bits;

            if (!parse_permissions(&text, *mode, is_directory, &bits))
                return false;
            bits &= allowed;
            if (operator == '=')
                *mode &= ~(who ? who : (mode_t)ALL);
            *mode = operator == '-' ? *mode & ~bits : *mode | bits;
        }
    } while (*text == ',' && *++text);
    return !*text;
}

void cu_format_mode(mode_t mode, char out[11])
{
    static const char types[] = "?pc?d?b?-?l?s???";

    strcpy(out, "?rwxrwxrwx");
    out[0] = types[(mode & S_IFMT) >> 12];
    for (int bit = 0; bit < 9; bit++)
        if (!(mode & (0400u >> bit)))
            out[1 + bit] = '-';
    if (mode & S_ISUID)
        out[3] = mode & 0100 ? 's' : 'S';
    if (mode & S_ISGID)
        out[6] = mode & 0010 ? 's' : 'S';
    if (mode & S_ISVTX)
        out[9] = mode & 0001 ? 't' : 'T';
}

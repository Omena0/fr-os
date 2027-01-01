/*
 * regex_match.c - regexec(): run the program of a regular expression on a text.
 *
 * Normally all ways to match are followed at the same time, one character after the other. So
 * the time only grows with the length of the text, whatever the expression is. That does not
 * work with references such as \1, as then the ways are different in what they have matched.
 * For those there is a second machine, which tries one way after the other.
 *
 * Of all matches it is the first one, and the longest one from there. Inside of that, groups
 * take as much as they can, from left to right.
 */
#include "regex_impl.h"
#include <regex.h>
#include <stdlib.h>
#include <string.h>

/* How long to look for a longer match after there is one, with references. */
#define PATIENCE 100000

struct text {
    const struct __regex *re;
    const char *s;
    regoff_t start, end;
    int flags;
};

/* The character that ends at `at`. */
static bool word_before(const struct text *t, regoff_t at)
{
    regoff_t limit = t->flags & REG_NOTBOL ? 0 : t->start, from = at - 1;
    wint_t c;

    if (at <= limit)
        return false;
    while (from > limit && at - from < 4 && (t->s[from] & 0xC0) == 0x80)
        from--;
    if (__regex_decode(t->s + from, (size_t)(at - from), &c) != at - from)
        return false;
    return __regex_is_word(c);
}

static bool word_after(const struct text *t, regoff_t at)
{
    wint_t c;

    if (at >= t->end)
        return false;
    __regex_decode(t->s + at, (size_t)(t->end - at), &c);
    return __regex_is_word(c);
}

/* Whether an instruction that takes no character lets this position pass. */
static bool is_place(const struct text *t, enum op op, regoff_t at)
{
    bool lines = t->re->flags & REG_NEWLINE;

    switch (op) {
    case OP_LINE_START:
        return at == t->start ? !(t->flags & REG_NOTBOL) || (lines && at && t->s[at - 1] == '\n')
                              : lines && t->s[at - 1] == '\n';
    case OP_LINE_END:
        return at == t->end ? !(t->flags & REG_NOTEOL) : lines && t->s[at] == '\n';
    case OP_TEXT_START:
        return at == t->start && !(t->flags & REG_NOTBOL);
    case OP_TEXT_END:
        return at == t->end && !(t->flags & REG_NOTEOL);
    case OP_WORD_START:
        return !word_before(t, at) && word_after(t, at);
    case OP_WORD_END:
        return word_before(t, at) && !word_after(t, at);
    case OP_WORD_EDGE:
        return word_before(t, at) != word_after(t, at);
    case OP_NO_WORD_EDGE:
        return word_before(t, at) == word_after(t, at);
    default:
        return true;
    }
}

static bool takes(const struct __regex *re, const struct instruction *in, wint_t c)
{
    bool any_case = re->flags & REG_ICASE;

    switch (in->op) {
    case OP_CHAR:        return (wint_t)in->a == c || (any_case && (wint_t)in->a == towlower(c));
    case OP_ANY:         return true;
    case OP_ANY_IN_LINE: return c != '\n';
    case OP_SET:         return __regex_set_has(&re->sets[in->a], c, any_case);
    default:             return false;
    }
}

static int character_length(const struct text *t, regoff_t at)
{
    wint_t unused;

    return at < t->end ? __regex_decode(t->s + at, (size_t)(t->end - at), &unused) : 1;
}

/* Go on to the next position where a match can start. Returns false if there is none. */
static bool find_start(const struct text *t, regoff_t *at)
{
    const struct __regex *re = t->re;

    while (*at < t->end) {
        unsigned char c = (unsigned char)t->s[*at];

        if (re->starts_line && !is_place(t, OP_LINE_START, *at)) {
            const char *newline;

            if (!(re->flags & REG_NEWLINE))
                return false;
            newline = memchr(t->s + *at, '\n', (size_t)(t->end - *at));
            if (!newline)
                return false;
            *at = newline + 1 - t->s;
            continue;
        }
        if (re->first[c / 64] >> (c % 64) & 1)
            return true;
        *at += character_length(t, *at);
    }
    return true;
}

/* ------------------------------------------------- all ways at the same time --- */

/* The ways that are still possible, the best one first. */
struct ways {
    int count;
    int *pc;
    regoff_t *slots;            /* `kept` for each of them */
};

struct machine {
    const struct text *text;
    int kept;
    unsigned *seen, round;      /* seen[pc] == round: this step has it already */
};

/* Follow everything that takes no character. What gets to the same place later is worse. */
static void add(struct machine *m, struct ways *list, int pc, regoff_t at, regoff_t *slots)
{
    for (;;) {
        const struct instruction *in = &m->text->re->code[pc];
        regoff_t before;

        if (m->seen[pc] == m->round)
            return;
        m->seen[pc] = m->round;
        switch (in->op) {
        case OP_JUMP:
            pc = in->a;
            break;
        case OP_SPLIT:
            add(m, list, in->a, at, slots);
            pc = in->b;
            break;
        case OP_SAVE:
            pc++;
            if (in->a >= m->kept)
                break;
            before = slots[in->a];
            slots[in->a] = at;
            add(m, list, pc, at, slots);
            slots[in->a] = before;
            return;
        case OP_MARK:
        case OP_PROGRESS:
            pc++;
            break;
        case OP_MATCH:
        case OP_CHAR:
        case OP_ANY:
        case OP_ANY_IN_LINE:
        case OP_SET:
        case OP_REFERENCE:
            list->pc[list->count] = pc;
            memcpy(list->slots + (size_t)list->count++ * (size_t)m->kept, slots,
                   (size_t)m->kept * sizeof(*slots));
            return;
        default:
            if (!is_place(m->text, in->op, at))
                return;
            pc++;
            break;
        }
    }
}

static bool is_better(const regoff_t *slots, const regoff_t *best)
{
    return best[0] < 0 || slots[0] < best[0] || (slots[0] == best[0] && slots[1] > best[1]);
}

/* `best` gets `kept` slots. Without a need for them, any match will do. */
static int run_together(const struct text *t, int kept, bool any_match, regoff_t *best)
{
    const struct __regex *re = t->re;
    struct machine m = { .text = t, .kept = kept, .round = 1 };
    size_t n = re->length, slots_size = (size_t)kept * sizeof(regoff_t);
    /* One allocation: two lists of slots, two of places, and what was seen. */
    regoff_t *memory = malloc(2 * n * slots_size + slots_size + 3 * n * sizeof(int));
    struct ways now = { 0 }, next = { 0 };
    regoff_t *empty;
    int result = REG_NOMATCH;

    if (!memory)
        return REG_ESPACE;
    now.slots = memory;
    next.slots = now.slots + n * (size_t)kept;
    empty = next.slots + n * (size_t)kept;
    now.pc = (int *)(empty + kept);
    next.pc = now.pc + n;
    m.seen = (unsigned *)(next.pc + n);
    memset(m.seen, 0, n * sizeof(*m.seen));
    for (int i = 0; i < kept; i++)
        empty[i] = best[i] = -1;

    for (regoff_t at = t->start;;) {
        struct ways other;
        wint_t c = 0;
        int length = 0;

        if (result) {
            if (!now.count && !find_start(t, &at))
                break;
            add(&m, &now, 0, at, empty);
        }
        if (!now.count && (!result || at >= t->end))
            break;
        if (at < t->end)
            length = __regex_decode(t->s + at, (size_t)(t->end - at), &c);
        m.round++;
        next.count = 0;
        for (int i = 0; i < now.count; i++) {
            const struct instruction *in = &re->code[now.pc[i]];
            regoff_t *slots = now.slots + (size_t)i * (size_t)kept;

            if (in->op == OP_MATCH) {
                if (is_better(slots, best))
                    memcpy(best, slots, slots_size);
                result = 0;
                if (any_match)
                    goto out;
            } else if (length && (result || slots[0] <= best[0]) && takes(re, in, c)) {
                add(&m, &next, now.pc[i] + 1, at + length, slots);
            }
        }
        if (!length)
            break;
        at += length;
        other = now;
        now = next;
        next = other;
    }
out:
    free(memory);
    return result;
}

/* ------------------------------------------------- one way after the other --- */

/* What to do when a way fails: go on somewhere else, or first put a slot back. */
struct choice {
    int pc;                     /* or -1 - slot */
    regoff_t at;
};

struct stack {
    struct choice *choices;
    size_t count, room;
};

static bool push(struct stack *stack, int pc, regoff_t at)
{
    if (stack->count == stack->room) {
        size_t room = stack->room ? stack->room * 2 : 64;
        struct choice *more = realloc(stack->choices, room * sizeof(*more));

        if (!more)
            return false;
        stack->choices = more;
        stack->room = room;
    }
    stack->choices[stack->count++] = (struct choice){ pc, at };
    return true;
}

/* How long what a group has matched is at this place, or -1 if it is not there. */
static regoff_t match_reference(const struct text *t, const regoff_t *group, regoff_t at)
{
    regoff_t length = group[1] - group[0];
    bool any_case = t->re->flags & REG_ICASE;
    const char *a = t->s + group[0], *b = t->s + at;

    if (group[0] < 0 || group[1] < 0 || at + length > t->end)
        return -1;
    return (any_case ? strncasecmp(a, b, (size_t)length) : memcmp(a, b, (size_t)length)) ? -1
                                                                                         : length;
}

static int run_from(const struct text *t, regoff_t start, struct stack *stack, regoff_t *slots,
                    regoff_t *best)
{
    const struct __regex *re = t->re;
    int pc = 0, result = REG_NOMATCH, patience = PATIENCE;
    regoff_t at = start;

    stack->count = 0;
    for (;;) {
        const struct instruction *in = &re->code[pc];
        bool fails = false;
        regoff_t length;
        wint_t c;

        switch (in->op) {
        case OP_MATCH:
            if (is_better(slots, best))
                memcpy(best, slots, (size_t)re->slots * sizeof(*slots));
            result = 0;
            if (at == t->end)
                return 0;               /* there is none that is longer */
            fails = true;
            break;
        case OP_JUMP:
            pc = in->a;
            break;
        case OP_SPLIT:
            if (!push(stack, in->b, at))
                return REG_ESPACE;
            pc = in->a;
            break;
        case OP_SAVE:
        case OP_MARK:
            if (!push(stack, -1 - in->a, slots[in->a]))
                return REG_ESPACE;
            slots[in->a] = at;
            pc++;
            break;
        case OP_PROGRESS:
            pc = slots[in->a] == at ? in->b : pc + 1;
            break;
        case OP_REFERENCE:
            length = match_reference(t, slots + 2 * in->a, at);
            fails = length < 0;
            at += fails ? 0 : length;
            pc++;
            break;
        case OP_CHAR:
        case OP_ANY:
        case OP_ANY_IN_LINE:
        case OP_SET:
            if (at < t->end) {
                length = __regex_decode(t->s + at, (size_t)(t->end - at), &c);
                fails = !takes(re, in, c);
                at += length;
            } else {
                fails = true;
            }
            pc++;
            break;
        default:
            fails = !is_place(t, in->op, at);
            pc++;
            break;
        }
        if (!result && !--patience)
            return 0;
        while (fails) {
            struct choice choice;

            if (!stack->count)
                return result;
            choice = stack->choices[--stack->count];
            if (choice.pc < 0) {
                slots[-1 - choice.pc] = choice.at;
            } else {
                pc = choice.pc;
                at = choice.at;
                fails = false;
            }
        }
    }
}

static int run_alone(const struct text *t, regoff_t *best)
{
    regoff_t *slots = malloc((size_t)t->re->slots * sizeof(*slots));
    struct stack stack = { 0 };
    int result = slots ? REG_NOMATCH : REG_ESPACE;

    for (regoff_t at = t->start; result == REG_NOMATCH && at <= t->end;
         at += character_length(t, at)) {
        if (!find_start(t, &at))
            break;
        for (int i = 0; i < t->re->slots; i++)
            slots[i] = best[i] = -1;
        result = run_from(t, at, &stack, slots, best);
    }
    free(stack.choices);
    free(slots);
    return result;
}

/* ------------------------------------------------------------ interface --- */

int regexec(const regex_t *in, const char *string, size_t count, regmatch_t *matches, int flags)
{
    const struct __regex *re = in->__program;
    struct text t = { .re = re, .s = string, .flags = flags };
    regoff_t few[20], *best = few;
    size_t slots;
    int result;

    if (flags & REG_STARTEND) {
        t.start = matches[0].rm_so;
        t.end = matches[0].rm_eo;
    } else {
        t.end = (regoff_t)strlen(string);
    }
    if (re->flags & REG_NOSUB)
        count = 0;
    slots = 2 * (count <= (size_t)re->groups ? count : (size_t)re->groups + 1);
    if (slots < 2)
        slots = 2;
    if (re->has_references)
        slots = (size_t)re->slots;
    if (slots > sizeof(few) / sizeof(*few)) {
        best = malloc(slots * sizeof(*best));
        if (!best)
            return REG_ESPACE;
    }
    result = re->has_references ? run_alone(&t, best)
                                : run_together(&t, (int)slots, count == 0, best);
    for (size_t i = 0; i < count && !result; i++) {
        bool is_group = i <= (size_t)re->groups && best[2 * i] >= 0 && best[2 * i + 1] >= 0;

        matches[i].rm_so = is_group ? best[2 * i] : -1;
        matches[i].rm_eo = is_group ? best[2 * i + 1] : -1;
    }
    if (best != few)
        free(best);
    return result;
}

/*
 * test_alpha.c - a module with parameters, a file in /proc and a symbol for others.
 */
#include <module.h>
#include <procfs.h>
#include <uapi/errno.h>

MODULE_DESCRIPTION("For the runtime tests");

static bool fail, flag;
static int number = -1;
static u32 size = 7;
static char text[8] = "none";
static int counter;             /* in .bss */

MODULE_PARAM(fail, "do not start");
MODULE_PARAM(flag, "a switch");
MODULE_PARAM(number, "a number");
MODULE_PARAM(size, "a number that is not negative");
MODULE_PARAM(text, "up to 7 letters");

int test_alpha_count(void);

int test_alpha_count(void)
{
    return ++counter;
}
EXPORT_SYMBOL(test_alpha_count);

static void show(struct textbuf *out)
{
    text_printf(out, "%d %d %u %s\n", flag, number, size, text);
}

static int alpha_init(void)
{
    return fail ? -ENODEV : procfs_add("test_alpha", show);
}

static void alpha_exit(void)
{
    procfs_remove("test_alpha");
}

module_init(alpha_init);
module_exit(alpha_exit);

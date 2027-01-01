/*
 * cmdline.h - the command line that the kernel was started with.
 */
#ifndef CMDLINE_H
#define CMDLINE_H

const char *boot_cmdline(void);         /* all of it */
const char *get_init_cmdline(void);     /* what init= says, or "" */

#endif /* CMDLINE_H */

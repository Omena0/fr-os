/*
 * symbol_table.h - the functions of the kernel, by address. tools/symbols.py writes the
 * file that defines these.
 */
#ifndef SYMBOL_TABLE_H
#define SYMBOL_TABLE_H

#include <types.h>

extern const u32 symbol_count;
extern const u32 symbol_starts[];               /* from _stext */
extern const u32 symbol_name_offsets[];         /* in symbol_names */
extern const u16 symbol_file_of[];              /* an index in symbol_files */
extern const char symbol_names[];
extern const char *const symbol_files[];

#endif /* SYMBOL_TABLE_H */

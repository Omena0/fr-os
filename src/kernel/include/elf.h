/*
 * elf.h - the ELF64 file format, for programs (mm/elf.c) and modules (module/loader.c).
 */
#ifndef ELF_H
#define ELF_H

#include <types.h>

#define EI_NIDENT      16
#define EI_CLASS        4
#define EI_DATA         5
#define EI_VERSION      6

#define ELFCLASS64      2
#define ELFDATA2LSB     1
#define EV_CURRENT      1

#define ET_REL          1
#define ET_EXEC         2
#define ET_DYN          3
#define EM_X86_64      62

struct elf64_ehdr {
    u8 e_ident[EI_NIDENT];
    u16 e_type;
    u16 e_machine;
    u32 e_version;
    u64 e_entry;
    u64 e_phoff;
    u64 e_shoff;
    u32 e_flags;
    u16 e_ehsize;
    u16 e_phentsize;
    u16 e_phnum;
    u16 e_shentsize;
    u16 e_shnum;
    u16 e_shstrndx;
} __packed;

/* Whether `image` begins with the header of a 64-bit file for this processor. */
static inline bool elf_is_x86_64(const void *image, size_t size)
{
    const struct elf64_ehdr *eh = image;

    return size >= sizeof(*eh) && eh->e_ident[0] == 0x7f && eh->e_ident[1] == 'E' &&
           eh->e_ident[2] == 'L' && eh->e_ident[3] == 'F' &&
           eh->e_ident[EI_CLASS] == ELFCLASS64 && eh->e_ident[EI_DATA] == ELFDATA2LSB &&
           eh->e_ident[EI_VERSION] == EV_CURRENT && eh->e_version == EV_CURRENT &&
           eh->e_machine == EM_X86_64;
}

/* ------------------------------------------------------------- segments ----- */

#define PT_NULL         0
#define PT_LOAD         1
#define PT_DYNAMIC      2
#define PT_INTERP       3
#define PT_NOTE         4
#define PT_PHDR         6
#define PT_TLS          7

#define PF_X            1
#define PF_W            2
#define PF_R            4

struct elf64_phdr {
    u32 p_type;
    u32 p_flags;
    u64 p_offset;
    u64 p_vaddr;
    u64 p_paddr;
    u64 p_filesz;
    u64 p_memsz;
    u64 p_align;
} __packed;

/* ------------------------------------------------------------- sections ----- */

#define SHT_PROGBITS    1
#define SHT_SYMTAB      2
#define SHT_STRTAB      3
#define SHT_RELA        4
#define SHT_NOBITS      8

#define SHF_WRITE       1
#define SHF_ALLOC       2
#define SHF_EXECINSTR   4

#define SHN_UNDEF       0
#define SHN_LORESERVE   0xFF00
#define SHN_ABS         0xFFF1

struct elf64_shdr {
    u32 sh_name;
    u32 sh_type;
    u64 sh_flags;
    u64 sh_addr;
    u64 sh_offset;
    u64 sh_size;
    u32 sh_link;
    u32 sh_info;
    u64 sh_addralign;
    u64 sh_entsize;
} __packed;

struct elf64_sym {
    u32 st_name;
    u8 st_info;
    u8 st_other;
    u16 st_shndx;
    u64 st_value;
    u64 st_size;
} __packed;

#define ELF_ST_BIND(info) ((info) >> 4)
#define ELF_ST_TYPE(info) ((info) & 0xF)
#define STB_WEAK        2
#define STT_FUNC        2

struct elf64_rela {
    u64 r_offset;
    u64 r_info;
    s64 r_addend;
} __packed;

#define ELF_R_SYM(info)  ((u32)((info) >> 32))
#define ELF_R_TYPE(info) ((u32)(info))

#define R_X86_64_64     1
#define R_X86_64_PC32   2
#define R_X86_64_PLT32  4
#define R_X86_64_32     10
#define R_X86_64_32S    11
#define R_X86_64_PC64   24

#endif /* ELF_H */

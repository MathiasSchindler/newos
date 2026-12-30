#include "platform.h"
#include "runtime.h"
#include "tool_util.h"
#include "object_util.h"
#include "objdump/disasm.h"

#include <limits.h>

#define MAX_SECTIONS 4096U
#define MAX_COMMANDS 4096U
#define MAX_SYMBOLS 1048576U
#define MAX_TABLE_BYTES (64U * 1024U * 1024U)
#define MAX_NAME 4096U
#define BLOCK_SIZE 16384U
#define CPU_X86_64 0x01000007U
#define CPU_ARM64 OBJECT_MACHO_CPU_TYPE_ARM64

typedef unsigned long long Address;

typedef struct {
    int header, sections, contents, symbols, relocs, disassemble, all, hide_bytes;
    const char *section, *function, *map;
    unsigned int cpu;
    Address start, stop;
} Options;

typedef struct {
    const char *name;
    Address value, size;
    unsigned int type, section;
} Symbol;

typedef struct {
    Symbol *items;
    size_t count;
} SymbolTable;

typedef struct {
    const char *name;
    char fixed_name[35];
    Address address, offset, size, bytes, flags;
    unsigned int type, link, info;
    Address entsize, reloc_offset, reloc_count;
    int code;
    SymbolTable symbols;
} Section;

typedef enum { ELF, MACHO, PE } Format;

typedef struct {
    int fd;
    const char *path;
    Address base, length;
    Format format;
    const char *format_name, *architecture, *type;
    unsigned int cpu, flags, commands, subsystem, timestamp;
    Address entry, image_base;
    Section *sections;
    unsigned int count;
    int sectionless;
    SymbolTable mach_symbols;
    ToolArray labels;
    RtArena arena;
    size_t table_bytes, symbol_count;
} Image;

static int within(const Image *image, Address offset, Address size) {
    return offset <= image->length && size <= image->length - offset;
}

static int read_region(const Image *image, Address offset, void *dest, size_t size) {
    return object_read_region(image->fd, image->base, image->length, offset, dest, size);
}

static void *table_data(Image *image, Address offset, Address size) {
    if (!size || size > MAX_TABLE_BYTES - image->table_bytes || !within(image, offset, size)) return 0;
    void *data = rt_arena_alloc(&image->arena, (size_t)size);
    if (!data || read_region(image, offset, data, (size_t)size) != 0) return 0;
    image->table_bytes += (size_t)size;
    return data;
}

static const char *table_name(const char *table, size_t size, unsigned int index) {
    if (!index) return "";
    if (!table || index >= size) return 0;
    size_t available = size - index;
    for (size_t i = 0; i < available && i <= MAX_NAME; ++i) {
        if (!table[index + i]) return table + index;
    }
    return 0;
}

static int allocate_sections(Image *image, unsigned int count) {
    if (count > MAX_SECTIONS) return -1;
    image->count = count;
    if (!count) return 0;
    image->sections = rt_arena_alloc_array(&image->arena, count, sizeof(Section));
    if (!image->sections) return -1;
    rt_memset(image->sections, 0, count * sizeof(Section));
    return 0;
}

static int load_symbols(Image *image, SymbolTable *table, Address offset, Address count, Address stride,
                        Address str_offset, Address str_size) {
    int mach = image->format == MACHO;
    if (!count) return 0;
    if (count > MAX_SYMBOLS - image->symbol_count || stride < (mach ? 16U : 24U) ||
        stride > MAX_TABLE_BYTES / count || !str_size) return -1;
    const char *names = table_data(image, str_offset, str_size);
    const unsigned char *entries = table_data(image, offset, count * stride);
    table->items = rt_arena_alloc_array(&image->arena, (size_t)count, sizeof(Symbol));
    if (!entries || !names || !table->items || (!mach && (names[0] || names[str_size - 1U]))) return -1;
    table->count = (size_t)count;
    image->symbol_count += table->count;
    for (size_t i = 0; i < table->count; ++i) {
        const unsigned char *raw = entries + i * stride;
        Symbol *sym = &table->items[i];
        sym->name = table_name(names, (size_t)str_size, tool_read_u32_le(raw));
        if (!sym->name) return -1;
        sym->value = tool_read_u64_le(raw + 8);
        sym->type = raw[4];
        sym->section = mach ? raw[5] : tool_read_u16_le(raw + 6);
        sym->size = mach ? 0ULL : tool_read_u64_le(raw + 16);
        if (mach && (sym->type & 0xeeU) == 0x0eU && (!sym->section || sym->section > image->count)) return -1;
        if (!mach && sym->section < 0xff00U && sym->section >= image->count) return -1;
    }
    return 0;
}

static const char *macho_section_type(unsigned int type) {
    switch (type) {
        case 0: return "regular";
        case 1: return "zerofill";
        case 2: return "cstring";
        case 3: return "literal4";
        case 4: return "literal8";
        case 8: return "stubs";
        case 12: return "gb-zerofill";
        case 14: return "literal16";
        case 18: return "tlv-zerofill";
        default: return "other";
    }
}

static int load_macho(Image *image, int need_symbols) {
    ObjectMachHeaderInfo header;
    ObjectMachSymtabInfo table;
    unsigned int count;
    if (object_macho_parse_header(image->fd, image->base, image->length, &header) != 0 ||
        header.sizeofcmds > image->length - 32U) return -1;
    image->format = MACHO;
    image->format_name = "mach-o-64";
    image->cpu = header.cputype;
    image->flags = header.flags;
    image->commands = header.ncmds;
    switch (header.filetype) {
        case 1: image->type = "object"; break;
        case 2: image->type = "executable"; break;
        case 6: image->type = "shared-library"; break;
        case 8: image->type = "bundle"; break;
        default: image->type = "unknown";
    }
    unsigned int capacity = header.sizeofcmds / 80U;
    if (capacity > MAX_SECTIONS) capacity = MAX_SECTIONS;
    ObjectMachSectionInfo *raw = rt_arena_alloc_array(&image->arena, capacity + 1U, sizeof(*raw));
    if (!raw || object_macho_load_layout(image->fd, image->base, image->length, &header, raw,
                                         capacity, MAX_COMMANDS, &count, &table, &image->entry) != 0 ||
        allocate_sections(image, count) != 0) return -1;
    for (unsigned int i = 0; i < count; ++i) {
        Section *s = &image->sections[i];
        const ObjectMachSectionInfo *m = &raw[i];
        size_t n = rt_strlen(m->segment);
        memcpy(s->fixed_name, m->segment, n);
        s->fixed_name[n++] = ',';
        rt_copy_string(s->fixed_name + n, sizeof(s->fixed_name) - n, m->section);
        s->name = s->fixed_name;
        s->type = m->flags & 255U;
        s->flags = m->flags;
        s->address = m->addr;
        s->offset = m->offset;
        s->size = m->size;
        if (s->type != 1U && s->type != 12U && s->type != 18U) {
            s->bytes = s->size;
            if (s->bytes && s->offset < 32ULL + header.sizeofcmds) return -1;
        }
        s->code = (m->flags & 0x80000400U) != 0 || s->type == 8U || !rt_strcmp(m->section, "__text");
        s->reloc_offset = m->reloff;
        s->reloc_count = m->nreloc;
        if (s->reloc_count && (!s->reloc_offset || !within(image, s->reloc_offset, s->reloc_count * 8ULL))) return -1;
    }
    if (table.nsyms && (!table.symoff || !table.stroff || !within(image, table.symoff, 16ULL * table.nsyms) ||
                        !within(image, table.stroff, table.strsize))) return -1;
    if (need_symbols) return load_symbols(image, &image->mach_symbols, table.symoff, table.nsyms,
                                          16U, table.stroff, table.strsize);
    return 0;
}

static const char *elf_section_type(unsigned int type) {
    switch (type) {
        case 0: return "NULL";
        case 1: return "PROGBITS";
        case 2: return "SYMTAB";
        case 3: return "STRTAB";
        case 4: return "RELA";
        case 8: return "NOBITS";
        case 9: return "REL";
        case 11: return "DYNSYM";
        default: return "OTHER";
    }
}

static int load_elf(Image *image, int need_symbols) {
    unsigned char header[64];
    if (read_region(image, 0, header, sizeof(header)) != 0 || header[4] != 2 || header[5] != 1) return -1;
    image->format = ELF;
    image->format_name = "elf64";
    unsigned int machine = tool_read_u16_le(header + 18);
    image->cpu = machine == 183U ? CPU_ARM64 : machine == 62U ? CPU_X86_64 : 0U;
    unsigned int type = tool_read_u16_le(header + 16);
    image->type = type == 1 ? "relocatable" : type == 2 ? "executable" : type == 3 ? "shared-object" : "unknown";
    image->entry = tool_read_u64_le(header + 24);
    image->flags = tool_read_u32_le(header + 48);
    Address phoff = tool_read_u64_le(header + 32), shoff = tool_read_u64_le(header + 40);
    unsigned int phsize = tool_read_u16_le(header + 54), phnum = tool_read_u16_le(header + 56);
    unsigned int stride = tool_read_u16_le(header + 58), count = tool_read_u16_le(header + 60);
    unsigned int names_index = tool_read_u16_le(header + 62);
    if (phnum && (!phoff || phsize < 56U || !within(image, phoff, (Address)phnum * phsize))) return -1;
    if (!count) {
        if (shoff || names_index || allocate_sections(image, phnum) != 0) return -1;
        image->sectionless = 1;
        image->count = 0;
        for (unsigned int i = 0; i < phnum; ++i) {
            unsigned char ph[56];
            if (read_region(image, phoff + (Address)i * phsize, ph, sizeof(ph)) != 0) return -1;
            if (tool_read_u32_le(ph) != 1 || !(tool_read_u32_le(ph + 4) & 1U)) continue;
            Section *s = &image->sections[image->count++];
            s->name = "LOAD";
            s->offset = tool_read_u64_le(ph + 8);
            s->address = tool_read_u64_le(ph + 16);
            s->bytes = s->size = tool_read_u64_le(ph + 32);
            if (s->bytes > tool_read_u64_le(ph + 40)) return -1;
            s->code = 1;
        }
        return 0;
    }
    if (!shoff || names_index >= count || !within(image, shoff, (Address)stride * count) ||
        allocate_sections(image, count) != 0) return -1;
    ObjectElfSectionInfo *raw = rt_arena_alloc_array(&image->arena, count, sizeof(*raw));
    if (!raw || object_elf_load_sections(image->fd, 0, image->length, shoff, count, stride, raw, MAX_SECTIONS) != 0) return -1;
    const ObjectElfSectionInfo *names = &raw[names_index];
    const char *strings = names_index ? table_data(image, names->offset, names->size) : 0;
    if (names_index && (!strings || names->type != 3U || strings[0] || strings[names->size - 1U])) return -1;
    for (unsigned int i = 0; i < count; ++i) {
        Section *s = &image->sections[i];
        s->name = table_name(strings, (size_t)names->size, raw[i].name);
        if (!s->name) return -1;
        s->type = raw[i].type;
        s->flags = raw[i].flags;
        s->address = raw[i].addr;
        s->offset = raw[i].offset;
        s->size = raw[i].size;
        if (s->type && s->type != 8U) s->bytes = s->size;
        s->code = (s->flags & 4U) != 0;
        s->link = raw[i].link;
        s->entsize = raw[i].entsize;
        if (s->type == 2U || s->type == 11U) {
            if (s->link >= count || raw[s->link].type != 3U || s->entsize < 24U || s->size % s->entsize) return -1;
            if (need_symbols && load_symbols(image, &s->symbols, s->offset, s->size / s->entsize, s->entsize,
                                             raw[s->link].offset, raw[s->link].size) != 0) return -1;
        } else if (s->type == 4U || s->type == 9U) {
            unsigned char info[4];
            if (s->link >= count || (raw[s->link].type != 2U && raw[s->link].type != 11U) ||
                s->entsize < (s->type == 4U ? 24U : 16U) || s->size % s->entsize ||
                read_region(image, shoff + (Address)i * stride + 44U, info, 4U) != 0) return -1;
            s->info = tool_read_u32_le(info);
            if (s->info >= count) return -1;
            s->reloc_count = s->size / s->entsize;
            s->reloc_offset = s->offset;
        }
    }
    return 0;
}

static const char *pe_subsystem_name(unsigned int subsystem) {
    switch (subsystem) {
        case 1: return "native";
        case 2: return "windows-gui";
        case 3: return "console";
        case 9: return "windows-ce";
        case 10: return "efi-application";
        case 11: return "efi-boot-service-driver";
        case 12: return "efi-runtime-driver";
        case 14: return "xbox";
        default: return "unknown";
    }
}

static int load_pe(Image *image) {
    unsigned char dos[64], coff[24], optional[70];
    if (read_region(image, 0, dos, sizeof(dos)) != 0) return -1;
    Address pe = tool_read_u32_le(dos + 60);
    if (read_region(image, pe, coff, sizeof(coff)) != 0 || tool_read_u32_le(coff) != 0x4550U) return -1;
    unsigned int machine = tool_read_u16_le(coff + 4), count = tool_read_u16_le(coff + 6);
    unsigned int optional_size = tool_read_u16_le(coff + 20);
    Address sections = pe + 24U + optional_size;
    if (optional_size < sizeof(optional) || read_region(image, pe + 24U, optional, sizeof(optional)) != 0 ||
        !within(image, sections, 40ULL * count) || allocate_sections(image, count) != 0) return -1;
    unsigned int magic = tool_read_u16_le(optional);
    if (magic != 0x20bU && magic != 0x10bU) return -1;
    image->format = PE;
    image->cpu = machine == 0x8664U ? CPU_X86_64 : machine == 0xaa64U ? CPU_ARM64 : 0U;
    if (image->cpu && magic != 0x20bU) return -1;
    image->format_name = image->cpu == CPU_ARM64 ? "pei-aarch64" : image->cpu == CPU_X86_64 ? "pei-x86-64" :
                         machine == 0x14cU ? "pei-i386" : "pe-coff";
    image->architecture = machine == 0x14cU ? "i386" : machine == 0x1c0U ? "arm" : machine == 0x1c4U ? "armv7" : 0;
    image->timestamp = tool_read_u32_le(coff + 8);
    image->flags = tool_read_u16_le(coff + 22);
    image->type = image->flags & 0x2000U ? "dll" : image->flags & 2U ? "executable" : "object";
    image->entry = tool_read_u32_le(optional + 16);
    image->image_base = magic == 0x20bU ? tool_read_u64_le(optional + 24) : tool_read_u32_le(optional + 28);
    image->subsystem = tool_read_u16_le(optional + 68);
    for (unsigned int i = 0; i < count; ++i) {
        unsigned char raw[40];
        Section *s = &image->sections[i];
        if (read_region(image, sections + 40ULL * i, raw, sizeof(raw)) != 0) return -1;
        tool_copy_printable_bytes(s->fixed_name, sizeof(s->fixed_name), raw, 8U);
        s->name = s->fixed_name;
        s->size = tool_read_u32_le(raw + 8);
        unsigned int rva = tool_read_u32_le(raw + 12);
        if (rva > ULLONG_MAX - image->image_base) return -1;
        s->address = image->image_base + rva;
        s->bytes = tool_read_u32_le(raw + 16);
        s->offset = tool_read_u32_le(raw + 20);
        if (s->bytes && s->offset < sections + 40ULL * count) return -1;
        s->flags = tool_read_u32_le(raw + 36);
        s->code = (s->flags & 0x20000020U) != 0U;
    }
    return 0;
}

static int load_image(Image *image, const Options *options) {
    long long size = platform_seek(image->fd, 0, PLATFORM_SEEK_END);
    unsigned char raw[4];
    if (size < 4) return -1;
    image->length = (Address)size;
    if (read_region(image, 0, raw, sizeof(raw)) != 0) return -1;
    unsigned int magic = tool_read_u32_le(raw);
    int need_symbols = options->symbols || options->disassemble || options->relocs;
    if (magic == 0x464c457fU) {
        if (load_elf(image, need_symbols) != 0) return -1;
    } else if (raw[0] == 'M' && raw[1] == 'Z') {
        if (load_pe(image) != 0) return -1;
    } else {
        if (magic == OBJECT_MACHO_FAT_MAGIC_LE || magic == OBJECT_MACHO_FAT_MAGIC_64_LE) {
            Address offset, length;
            if (object_macho_select_fat_slice(image->fd, options->cpu ? options->cpu : CPU_ARM64,
                                               64U, &offset, &length) != 0 ||
                !length || !within(image, offset, length)) return -1;
            image->base = offset;
            image->length = length;
        }
        if (load_macho(image, need_symbols) != 0) return -1;
    }
    if (!image->architecture) {
        image->architecture = image->cpu == CPU_ARM64 ? "aarch64" : image->cpu == CPU_X86_64 ? "x86-64" : "unknown";
    }
    Address remaining = image->length;
    for (unsigned int i = 0; i < image->count; ++i) {
        Section *s = &image->sections[i];
        if ((s->bytes && !within(image, s->offset, s->bytes)) || s->bytes > ULLONG_MAX - s->address ||
            s->size > ULLONG_MAX - s->address || s->bytes > remaining) return -1;
        remaining -= s->bytes;
        if (image->format == MACHO) {
            if (s->reloc_count > remaining / 8U) return -1;
            remaining -= s->reloc_count * 8U;
        }
    }
    return 0;
}

#include "objdump/output.h"

static int selected(const Image *image, const Section *s, const Options *options) {
    if (!options->section || rt_strcmp(options->section, s->name) == 0) return 1;
    if (image->format == MACHO) {
        const char *part = s->name;
        while (*part && *part != ',') ++part;
        return *part && rt_strcmp(part + 1U, options->section) == 0;
    }
    return 0;
}

static int compare_labels(const void *a, const void *b) {
    const Symbol *left = *(const Symbol *const *)a;
    const Symbol *right = *(const Symbol *const *)b;
    if (left->section != right->section) return left->section < right->section ? -1 : 1;
    if (left->value != right->value) return left->value < right->value ? -1 : 1;
    if (left->type != right->type) return left->type > right->type ? -1 : 1;
    return rt_strcmp(left->name, right->name);
}

static int parse_address(const char *text, Address *value) {
    if (text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) return rt_parse_uint(text, value);
    return rt_strlen(text + 2) <= 16U ? tool_parse_unsigned_auto(text, value) : -1;
}

/* The compact linker can omit the entire on-disk symbol table. */
static int map_labels(Image *image, const Options *options, int fd) {
    ToolRecordReader reader;
    char line[8192], name[MAX_NAME + 8U], address[32], size[32];
    int more, mach = image->format == MACHO;
    if (image->format == PE) return -1;
    tool_record_reader_init(&reader, fd, '\n');
    if (tool_record_reader_next(&reader, line, sizeof(line), &more) || !more ||
        rt_strcmp(line, mach ? "newos macho linker map" : "newos linker map")) return -1;
    for (;;) {
        if (tool_record_reader_next(&reader, line, sizeof(line), &more)) return -1;
        if (!more) return image->labels.count ? 0 : -1;
        if (!tool_starts_with(line, mach ? "symbol " : "0x")) continue;
        const char *cursor = line + (mach ? 7U : 0U);
        if (!tool_next_token(&cursor, address, sizeof(address)) || !tool_next_token(&cursor, size, sizeof(size)) ||
            !tool_next_token(&cursor, name, sizeof(name))) return -1;
        const char *label;
        if (mach) {
            if (rt_strcmp(name, "__TEXT,__text")) continue;
            if (!tool_next_token(&cursor, name, sizeof(name))) return -1;
            label = name;
        } else {
            label = tool_newlinker_text_symbol_name(name);
            if (!label) continue;
        }
        Address addr, length;
        size_t n = rt_strlen(label);
        if (n > MAX_NAME || rt_strlen(name) == sizeof(name) - 1U || rt_strlen(address) == sizeof(address) - 1U ||
            rt_strlen(size) == sizeof(size) - 1U || parse_address(address, &addr) || rt_parse_uint(size, &length) ||
            (image->cpu == CPU_ARM64 && (addr & 3U))) return -1;
        if (!length) continue;
        unsigned int i = 0U;
        for (; i < image->count; ++i) {
            const Section *s = &image->sections[i];
            if (!s->code || (mach && rt_strcmp(s->name, "__TEXT,__text")) ||
                addr < s->address || addr - s->address >= s->bytes) continue;
            if (length > s->bytes - (addr - s->address)) return -1;
            if (!selected(image, s, options)) break;
            if (image->symbol_count >= MAX_SYMBOLS || n + 1U > MAX_TABLE_BYTES - image->table_bytes) return -1;
            Symbol *sym = rt_arena_alloc(&image->arena, sizeof(*sym) + n + 1U);
            const Symbol **slot = tool_array_append(&image->labels);
            if (!slot || !sym) return -1;
            memcpy(sym + 1, label, n + 1U);
            *sym = (Symbol){(const char *)(sym + 1), addr, length, 0U, i + mach};
            *slot = sym;
            ++image->symbol_count;
            image->table_bytes += n + 1U;
            break;
        }
        if (i == image->count) return -1;
    }
}

static int process_symbols(Image *image, const Options *options, DumpOutput *out) {
    int mach = image->format == MACHO;
    if (options->symbols && !out->json) {
        if (mach && !image->mach_symbols.count) emit(out, "No Mach-O symbol table is available.\n");
        if (image->format == PE) emit(out, "Symbol dumping for PE/COFF inputs is not implemented yet.\n");
    }
    for (unsigned int i = 0; i < (mach ? 1U : image->count); ++i) {
        const SymbolTable *table = mach ? &image->mach_symbols : &image->sections[i].symbols;
        if (!table->count) continue;
        if (options->symbols && !out->json) {
            emit(out, "SYMBOL TABLE: ");
            emit_name(out, mach ? "LC_SYMTAB" : image->sections[i].name);
            emit(out, "\n");
        }
        for (size_t j = 0; j < table->count && !out->failed; ++j) {
            const Symbol *sym = table->items + j;
            unsigned int index = sym->section - (mach ? 1U : 0U);
            const Section *section = index < image->count && sym->section ? &image->sections[index] : 0;
            if (options->section && (!section || !selected(image, section, options))) continue;
            if (options->symbols) symbol_row(out, image, sym);
            if (!options->disassemble || !section || (!section->code && (!options->all || options->function)) ||
                !*sym->name || sym->value < section->address ||
                (image->cpu == CPU_ARM64 && (sym->value - section->address) % 4U) ||
                sym->value - section->address >= section->bytes) continue;
            if (mach) {
                if ((sym->type & 0xeeU) != 0x0eU || tool_starts_with(sym->name, "ltmp")) continue;
            } else {
                unsigned int type = sym->type & 15U;
                if ((type != 2U && type != 0U) || sym->name[0] == '$') continue;
            }
            const Symbol **slot = tool_array_append(&image->labels);
            if (!slot) return -1;
            *slot = sym;
        }
    }
    if (image->labels.count > 1U) rt_sort(image->labels.data, image->labels.count, sizeof(Symbol *), compare_labels);
    return 0;
}

static const char *relocation_type(const Image *image, unsigned int type) {
    if (image->format == MACHO) {
        static const char x86[][13] = {
            "UNSIGNED", "SIGNED", "BRANCH", "GOT_LOAD", "GOT", "SUBTRACTOR",
            "SIGNED_1", "SIGNED_2", "SIGNED_4", "TLV"
        };
        if (image->cpu == CPU_ARM64) return tool_macho_arm64_relocation_name(type);
        if (image->cpu == CPU_X86_64 && type < sizeof(x86) / sizeof(x86[0])) return x86[type];
    } else if (image->cpu == CPU_X86_64) {
        return tool_elf_x86_64_relocation_name(type);
    } else if (image->cpu == CPU_ARM64) {
        switch (type) {
            case 0: return "R_AARCH64_NONE";
            case 257: return "R_AARCH64_ABS64";
            case 258: return "R_AARCH64_ABS32";
            case 260: return "R_AARCH64_PREL64";
            case 261: return "R_AARCH64_PREL32";
            case 275: return "R_AARCH64_ADR_PREL_PG_HI21";
            case 277: return "R_AARCH64_ADD_ABS_LO12_NC";
            case 282: return "R_AARCH64_JUMP26";
            case 283: return "R_AARCH64_CALL26";
            case 286: return "R_AARCH64_LDST64_ABS_LO12_NC";
            case 311: return "R_AARCH64_ADR_GOT_PAGE";
            case 312: return "R_AARCH64_LD64_GOT_LO12_NC";
            case 1025: return "R_AARCH64_GLOB_DAT";
            case 1026: return "R_AARCH64_JUMP_SLOT";
            case 1027: return "R_AARCH64_RELATIVE";
        }
    }
    return "UNKNOWN";
}

static void signed_number(DumpOutput *out, Address value) {
    if (value > LLONG_MAX) {
        emit(out, "-");
        value = 0ULL - value;
    }
    number(out, value);
}

static int relocations(const Image *image, const Options *options, DumpOutput *out) {
    int mach = image->format == MACHO;
    int relocatable = image->format == ELF && !rt_strcmp(image->type, "relocatable");
    int found = 0;
    unsigned char block[BLOCK_SIZE];
    for (unsigned int i = 0; i < image->count; ++i) {
        const Section *s = &image->sections[i];
        if (!s->reloc_count) continue;
        const Section *target = mach || !s->info ? s : &image->sections[s->info];
        if (!selected(image, target, options) && !selected(image, s, options)) continue;
        const SymbolTable *symbols = mach ? &image->mach_symbols : &image->sections[s->link].symbols;
        if (!mach && s->entsize > sizeof(block)) return -1;
        size_t stride = mach ? 8U : (size_t)s->entsize;
        found = 1;
        if (!out->json) {
            emit(out, "RELOCATION RECORDS FOR [");
            emit_name(out, target->name);
            emit(out, "]:\n");
        }
        for (Address pos = 0; pos < s->reloc_count && !out->failed;) {
            size_t count = sizeof(block) / stride;
            if (count > s->reloc_count - pos) count = (size_t)(s->reloc_count - pos);
            if (read_region(image, s->reloc_offset + pos * stride, block, count * stride) != 0) return -1;
            for (size_t j = 0; j < count; ++j) {
                const unsigned char *raw = block + j * stride;
                Address address = mach ? tool_read_u32_le(raw) : tool_read_u64_le(raw);
                Address info = mach ? tool_read_u32_le(raw + 4) : tool_read_u64_le(raw + 8);
                unsigned int idx = mach ? info & 0xffffffU : (unsigned int)(info >> 32);
                unsigned int type = mach ? (unsigned int)(info >> 28) : (unsigned int)info;
                unsigned int length = (info >> 25) & 3U;
                int external = !mach || (info & 0x08000000U);
                int pcrel = (info & 0x01000000U) != 0;
                const char *kind = relocation_type(image, type);
                if (external && idx >= symbols->count) return -1;
                if (relocatable && s->info && type && address >= target->size) return -1;
                if (mach && (address >= s->size || (1ULL << length) > s->size - address)) return -1;
                int addend = mach && image->cpu == CPU_ARM64 && type == 10U;
                if (mach && !external && !addend && idx > image->count) return -1;
                const char *name = external ? symbols->items[idx].name : 0;
                if (out->json) {
                    json_begin(out, image, "relocation");
                    if (mach) {
                        char segment[17];
                        rt_copy_string(segment, sizeof(segment), s->name);
                        size_t n = 0U;
                        while (segment[n] && segment[n] != ',') ++n;
                        segment[n] = '\0';
                        json_string(out, "segment", segment);
                        json_string(out, "section", s->name + n + 1U);
                        json_uint(out, "length", length);
                        emit(out, pcrel ? ",\"pcrel\":true" : ",\"pcrel\":false");
                        emit(out, external ? ",\"external\":true" : ",\"external\":false");
                    } else {
                        json_string(out, "section", target->name);
                    }
                    json_uint(out, "offset", address);
                    json_string(out, "type", kind);
                    json_uint(out, "type_id", type);
                    if (addend) {
                        emit(out, ",\"addend\":");
                        signed_number(out, sign_extend(idx, 24));
                    } else json_uint(out, external ? "symbol_index" : "section_ordinal", idx);
                    if (external) json_string(out, "symbol", name);
                    if (!mach && s->type == 4U) {
                        emit(out, ",\"addend\":");
                        signed_number(out, tool_read_u64_le(raw + 16));
                    }
                    json_end(out);
                } else {
                    hex_value(out, address);
                    emit(out, " ");
                    emit(out, kind);
                    if (mach) {
                        emit(out, " length=");
                        number(out, length);
                        emit(out, pcrel ? " pcrel=1" : " pcrel=0");
                        emit(out, external ? " extern=1" : " extern=0");
                    } else {
                        emit(out, " type=");
                        number(out, type);
                    }
                    emit(out, " ");
                    if (addend) {
                        emit(out, "addend=");
                        signed_number(out, sign_extend(idx, 24));
                    } else if (name && *name) emit_name(out, name);
                    else {
                        emit(out, external ? "symbol[" : "section[");
                        number(out, idx);
                        emit(out, "]");
                    }
                    if (!mach && s->type == 4U) {
                        emit(out, " addend=");
                        signed_number(out, tool_read_u64_le(raw + 16));
                    }
                    emit(out, "\n");
                }
            }
            pos += count;
        }
    }
    if (!found && !out->json) {
        if (mach) emit(out, "No Mach-O relocations are available.\n");
        else if (image->format == PE) emit(out, "Relocation dumping for PE/COFF inputs is not implemented yet.\n");
        else emit(out, "No ELF relocations are available.\n");
    }
    return 0;
}

static size_t label_at_or_after(const Image *image, unsigned int section, Address addr) {
    const Symbol *const *labels = (const Symbol *const *)image->labels.data;
    size_t low = 0U, high = image->labels.count;
    while (low < high) {
        size_t mid = low + (high - low) / 2U;
        const Symbol *sym = labels[mid];
        if (sym->section < section || (sym->section == section && sym->value < addr)) low = mid + 1U;
        else high = mid;
    }
    return low;
}

static const Symbol *find_function(const Image *image, const char *name) {
    const Symbol *const *labels = (const Symbol *const *)image->labels.data;
    const Symbol *alias = 0;
    for (size_t i = 0; i < image->labels.count; ++i) {
        const Symbol *sym = labels[i];
        if (!rt_strcmp(name, sym->name)) return sym;
        if (image->format == MACHO && !rt_strcmp(name, tool_display_symbol_name(sym->name))) alias = sym;
    }
    return alias;
}

static int dump_range(const Image *image, const Options *options, DumpOutput *out, unsigned int index,
                      int disassemble, const Symbol *function) {
    const Section *s = &image->sections[index];
    const Symbol *const *labels = (const Symbol *const *)image->labels.data;
    unsigned int ordinal = index + (image->format == MACHO);
    Address start = s->address, end = start + s->bytes;
    int arm = image->cpu == CPU_ARM64;
    if (disassemble && image->format == PE && s->size && s->size < s->bytes) end = start + s->size;
    if (function) {
        if (function->section != ordinal) return 0;
        start = function->value;
        if (function->size) {
            if (function->size > end - start) return -1;
            end = start + function->size;
        } else {
            size_t next = label_at_or_after(image, ordinal, start + 1U);
            if (next < image->labels.count && labels[next]->section == ordinal) end = labels[next]->value;
        }
    }
    if (options->start > start) start = options->start;
    if (options->stop < end) end = options->stop;
    if (start >= end) return 0;
    if (disassemble && arm && (start - s->address) % 4U) {
        Address skip = 4U - (start - s->address) % 4U;
        if (skip >= end - start) return 0;
        start += skip;
    }
    if (!out->json) {
        emit(out, disassemble ? "Disassembly of section " : "Contents of section ");
        emit_name(out, s->name);
        emit(out, disassemble ? ":\n" : "\n");
    }
    size_t label = label_at_or_after(image, ordinal, start);
    unsigned char buffer[BLOCK_SIZE + 15U];
    while (start < end && !out->failed) {
        size_t limit = disassemble ? sizeof(buffer) : BLOCK_SIZE;
        size_t size = end - start < limit ? (size_t)(end - start) : limit;
        if (read_region(image, s->offset + (start - s->address), buffer, size) != 0) return -1;
        size_t i = 0U;
        /* The extra bytes let an x86 instruction straddle a block boundary. */
        while (i < size && i < BLOCK_SIZE && !out->failed) {
            Address addr = start + i;
            size_t available = size - i;
            if (!disassemble) {
                size_t n = available < 16U ? available : 16U;
                bytes_row(out, image, s, addr, buffer + i, n, 0, 0, 0);
                i += n;
                continue;
            }
            const char *name = 0;
            while (label < image->labels.count && labels[label]->section == ordinal && labels[label]->value <= addr) {
                if (labels[label]->value == addr && !name) name = labels[label]->name;
                ++label;
            }
            if (function && addr == function->value) name = function->name;
            if (label < image->labels.count && labels[label]->section == ordinal && labels[label]->value - addr < available) {
                available = (size_t)(labels[label]->value - addr);
            }
            Instruction ins;
            size_t n = decode_instruction(&ins, arm, buffer + i, available, addr);
            bytes_row(out, image, s, addr, buffer + i, n, &ins, name, options->hide_bytes);
            i += n;
        }
        start += i;
    }
    return 0;
}

static const char *inspect(Image *image, const Options *options, DumpOutput *out) {
    if (load_image(image, options) != 0) return "unsupported or invalid object file ";
    if (options->cpu && options->cpu != image->cpu) return "requested architecture unavailable in ";
    if (options->disassemble && image->cpu != CPU_ARM64 && image->cpu != CPU_X86_64) {
        return "unsupported instruction architecture in ";
    }
    if (options->header) file_header(out, image);
    if (options->sections && !out->json) emit(out, "Sections:\n");
    int matched = 0;
    for (unsigned int i = 0; i < image->count; ++i) {
        if (!selected(image, &image->sections[i], options)) continue;
        matched = 1;
        if (options->sections && !image->sectionless) section_header(out, image, i);
    }
    if (options->section && !matched) return "section not found in ";
    if (options->map) {
        int fd = platform_open_read(options->map);
        if (fd < 0) return "cannot open linker map for ";
        int result = map_labels(image, options, fd);
        platform_close(fd);
        if (result) return "invalid or incompatible linker map for ";
    }
    if ((options->symbols || options->disassemble) && process_symbols(image, options, out) != 0) {
        return "cannot index symbols in ";
    }
    if (options->relocs && relocations(image, options, out) != 0) return "invalid relocations in ";
    const Symbol *function = options->function ? find_function(image, options->function) : 0;
    if (options->function && !function) return "function not found in ";
    for (unsigned int i = 0; i < image->count && !out->failed; ++i) {
        const Section *s = &image->sections[i];
        if (!s->bytes || !selected(image, s, options)) continue;
        if (options->contents && dump_range(image, options, out, i, 0, 0) != 0) return "cannot read section in ";
        if (options->disassemble && (s->code || options->all) &&
            dump_range(image, options, out, i, 1, function) != 0) return "invalid instruction range in ";
    }
    return 0;
}

#define USAGE "[-fhstrdD] [-j SECTION] [--disassemble[=SYMBOL]] [--function SYMBOL] [--map FILE] [--arch=ARCH] [--start-address=N] [--stop-address=N] [--no-show-raw-insn] [--json] FILE ..."

static const char *option_value(const char *arg, const char *name, int *index, int argc, char **argv) {
    size_t length = rt_strlen(name);
    if (rt_strncmp(arg, name, length)) return 0;
    if (arg[length] == '=') return arg + length + 1U;
    if (!arg[length] && *index < argc) return argv[(*index)++];
    return 0;
}

static void file_error(const char *message, const char *path) {
    size_t size = rt_strlen(path);
    for (size_t i = 0; i < size;) {
        unsigned int cp;
        if (rt_utf8_decode(path, size, &i, &cp) || cp < 32U || (cp >= 127U && cp < 160U)) {
            char safe[MAX_NAME + 1U];
            tool_copy_printable_bytes(safe, sizeof(safe), (const unsigned char *)path, size);
            tool_write_error("objdump", message, safe);
            return;
        }
    }
    tool_write_error("objdump", message, path);
}

int main(int argc, char **argv) {
    Options options = {0};
    DumpOutput out;
    int i = 1, status = 0;
    options.stop = ULLONG_MAX;
    tool_output_buffer_init(&out.buffer, 1);
    out.json = out.failed = 0;
    while (i < argc && argv[i][0] == '-') {
        const char *arg = argv[i++], *value;
        if (!rt_strcmp(arg, "--")) break;
        if (!rt_strcmp(arg, "--help")) {
            tool_write_usage("objdump", USAGE);
            return 0;
        }
        if (!rt_strcmp(arg, "--json")) {
            out.json = 1;
            tool_json_set_enabled(1);
        } else if (!rt_strcmp(arg, "--disassemble")) options.disassemble = 1;
        else if (!rt_strcmp(arg, "--disassemble-all")) options.all = options.disassemble = 1;
        else if (!rt_strcmp(arg, "--no-show-raw-insn")) options.hide_bytes = 1;
        else if (!rt_strcmp(arg, "--file-headers")) options.header = 1;
        else if (!rt_strcmp(arg, "--section-headers")) options.sections = 1;
        else if (!rt_strcmp(arg, "--full-contents")) options.contents = 1;
        else if (!rt_strcmp(arg, "--syms")) options.symbols = 1;
        else if (!rt_strcmp(arg, "--reloc")) options.relocs = 1;
        else if ((value = option_value(arg, "--disassemble", &i, argc, argv)) ||
                 (value = option_value(arg, "--function", &i, argc, argv))) {
            if (!*value) goto usage;
            options.disassemble = 1;
            options.function = value;
        } else if ((value = option_value(arg, "--map", &i, argc, argv))) {
            if (!*value) goto usage;
            options.map = value;
            options.disassemble = 1;
        } else if ((value = option_value(arg, "--section", &i, argc, argv))) {
            if (!*value) goto usage;
            options.section = value;
        } else if ((value = option_value(arg, "--arch", &i, argc, argv))) {
            if (!rt_strcmp(value, "aarch64") || !rt_strcmp(value, "arm64")) options.cpu = CPU_ARM64;
            else if (!rt_strcmp(value, "x86-64") || !rt_strcmp(value, "x86_64")) options.cpu = CPU_X86_64;
            else goto usage;
        } else if ((value = option_value(arg, "--start-address", &i, argc, argv))) {
            if (parse_address(value, &options.start) != 0) goto usage;
        } else if ((value = option_value(arg, "--stop-address", &i, argc, argv))) {
            if (parse_address(value, &options.stop) != 0) goto usage;
        } else {
            if (!arg[1]) goto usage;
            const char *flag = arg + 1;
            while (*flag) {
                switch (*flag++) {
                    case 'f': options.header = 1; break;
                    case 'h': options.sections = 1; break;
                    case 's': options.contents = 1; break;
                    case 't': options.symbols = 1; break;
                    case 'r': options.relocs = 1; break;
                    case 'd': options.disassemble = 1; break;
                    case 'D': options.all = options.disassemble = 1; break;
                    case 'j':
                        if (*flag) {
                            options.section = flag;
                            flag += rt_strlen(flag);
                        } else if (i < argc && *argv[i]) options.section = argv[i++];
                        else goto usage;
                        break;
                    default: goto usage;
                }
            }
        }
    }
    if (i == argc || options.start >= options.stop) goto usage;
    if (!(options.header || options.sections || options.contents || options.symbols || options.relocs ||
          options.disassemble)) options.header = options.sections = 1;
    for (; i < argc; ++i) {
        Image image = {0};
        image.path = argv[i];
        image.fd = platform_open_read(image.path);
        if (image.fd < 0) {
            file_error("cannot open ", image.path);
            status = 1;
            continue;
        }
        rt_arena_init(&image.arena, 0U);
        tool_array_init(&image.labels, sizeof(Symbol *));
        const char *error = inspect(&image, &options, &out);
        tool_array_free(&image.labels);
        rt_arena_destroy(&image.arena);
        platform_close(image.fd);
        if (out.failed || tool_output_buffer_flush(&out.buffer) != 0) {
            tool_write_error("objdump", "write error", 0);
            return 1;
        }
        if (error) {
            file_error(error, image.path);
            status = 1;
        }
    }
    return status;
usage:
    tool_write_usage("objdump", USAGE);
    return 1;
}

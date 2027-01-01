#include "linker_internal.h"

static int symbol_value(const LinkObject *object, const unsigned char *symbol, uint64_t *value_out, char *error_out, size_t error_size) {
    uint16_t shndx = read_u16(symbol + 6);
    uint64_t value = read_u64(symbol + 8);
    const LinkSection *section;
    const char *name;
    int global_index;

    if (shndx == SHN_ABS) {
        *value_out = value;
        return 0;
    }
    if (shndx != SHN_UNDEF) {
        section = find_link_section_const(object, shndx);
        if (section != 0) {
            if (section_uses_merge_string_pool(section)) {
                const LinkSection *master = &linker_objects[linker_merge_master_object_index].sections[linker_merge_master_section_index];
                uint64_t merged_offset;

                if (translate_merge_string_offset(object, section, value, &merged_offset)) {
                    *value_out = LINKER_BASE_VADDR + master->out_offset + merged_offset;
                    return 0;
                }
            }
#if COMPILER_LINKER_ENABLE_CONST_MERGE
            if (section_uses_merge_const_pool(section)) {
                const LinkSection *master = &linker_objects[linker_merge_const_master_object_index].sections[linker_merge_const_master_section_index];
                uint64_t merged_offset;

                if (translate_merge_const_offset(object, section, value, &merged_offset)) {
                    *value_out = LINKER_BASE_VADDR + master->out_offset + merged_offset;
                    return 0;
                }
            }
#endif
            if (section->folded) {
                const LinkSection *folded = &linker_objects[section->fold_object_index].sections[section->fold_section_index];
                *value_out = LINKER_BASE_VADDR + folded->out_offset + section->fold_addend + value;
                return 0;
            }
            *value_out = LINKER_BASE_VADDR + section->out_offset + value;
            return 0;
        }
        set_link_error(error_out, error_size, "unsupported symbol section", object->path);
        return -1;
    }

    name = symbol_name(object, symbol);
    global_index = linker_find_global(name);
    if (global_index < 0) {
        set_link_error(error_out, error_size, "undefined symbol", name);
        return -1;
    }
    *value_out = linker_globals[global_index].value;
    return 0;
}

static int relocation_symbol_value(const LinkObject *object,
                                   const unsigned char *symbol,
                                   uint32_t type,
                                   int64_t addend,
                                   uint64_t *value_out,
                                   int64_t *addend_out,
                                   char *error_out,
                                   size_t error_size) {
    uint16_t shndx = read_u16(symbol + 6);

    *addend_out = addend;
    if (shndx != SHN_UNDEF && shndx != SHN_ABS) {
        const LinkSection *section = find_link_section_const(object, shndx);

        if (section != 0 && section_uses_merge_string_pool(section)) {
            uint64_t symbol_offset = read_u64(symbol + 8);
            uint64_t input_offset;
            uint64_t merged_offset;
            const LinkSection *master = &linker_objects[linker_merge_master_object_index].sections[linker_merge_master_section_index];
            uint64_t input_size = merge_string_input_size(section);
            int64_t relocation_bias = (type == R_X86_64_PC32 || type == R_X86_64_PLT32) ? -4LL : 0LL;
            int64_t string_addend = addend - relocation_bias;

            if (string_addend < 0 || (uint64_t)string_addend > input_size || symbol_offset > input_size - (uint64_t)string_addend) {
                set_link_error(error_out, error_size, "invalid merge string relocation", object->path);
                return -1;
            }
            input_offset = symbol_offset + (uint64_t)string_addend;
            if (!translate_merge_string_offset(object, section, input_offset, &merged_offset)) {
                set_link_error(error_out, error_size, "invalid merge string relocation", object->path);
                return -1;
            }
            *value_out = LINKER_BASE_VADDR + master->out_offset + merged_offset;
            *addend_out = relocation_bias;
            return 0;
        }
#if COMPILER_LINKER_ENABLE_CONST_MERGE
        if (section != 0 && section_uses_merge_const_pool(section)) {
            uint64_t symbol_offset = read_u64(symbol + 8);
            uint64_t input_offset;
            uint64_t merged_offset;
            const LinkSection *master = &linker_objects[linker_merge_const_master_object_index].sections[linker_merge_const_master_section_index];
            uint64_t input_size = merge_const_input_size(section);
            int64_t relocation_bias = (type == R_X86_64_PC32 || type == R_X86_64_PLT32) ? -4LL : 0LL;
            int64_t const_addend = addend - relocation_bias;

            if (const_addend < 0 || (uint64_t)const_addend > input_size || symbol_offset > input_size - (uint64_t)const_addend) {
                set_link_error(error_out, error_size, "invalid merge constant relocation range", symbol_name(object, symbol));
                return -1;
            }
            input_offset = symbol_offset + (uint64_t)const_addend;
            if (!translate_merge_const_offset(object, section, input_offset, &merged_offset)) {
                set_link_error(error_out, error_size, "merge constant not found in output pool", symbol_name(object, symbol));
                return -1;
            }
            *value_out = LINKER_BASE_VADDR + master->out_offset + merged_offset;
            *addend_out = relocation_bias;
            return 0;
        }
#endif
    }
    return symbol_value(object, symbol, value_out, error_out, error_size);
}

int collect_globals(LinkObject *objects, size_t object_count, char *error_out, size_t error_size) {
    size_t i;

    reset_global_index();
    for (i = 0; i < object_count; ++i) {
        LinkObject *object = &objects[i];
        uint32_t symbol_count = (uint32_t)(object->symtab_size / object->symtab_entsize);
        uint32_t symbol_index;

        if (!object->live) {
            continue;
        }
        for (symbol_index = 0; symbol_index < symbol_count; ++symbol_index) {
            const unsigned char *symbol = symbol_entry(object, symbol_index);
            unsigned int bind;
            uint16_t shndx;
            uint64_t value;

            if (symbol == 0) {
                set_link_error(error_out, error_size, "invalid symbol table", object->path);
                return -1;
            }
            bind = (unsigned int)(symbol[4] >> 4U);
            shndx = read_u16(symbol + 6);
            if (bind != STB_GLOBAL || shndx == SHN_UNDEF) {
                continue;
            }
            if (shndx != SHN_ABS) {
                const LinkSection *section = find_link_section_const(object, shndx);
                if (section == 0 || !section->live) {
                    continue;
                }
            }
            if (symbol_value(object, symbol, &value, error_out, error_size) != 0) {
                return -1;
            }
            if (linker_add_global(symbol_name(object, symbol), value, error_out, error_size) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static const char *patch_aarch64(unsigned char *patch, uint32_t type, uint64_t value, uint64_t place, uint64_t flags) {
    int64_t delta = (int64_t)(value - place);
    uint32_t word;
    uint32_t immediate;
    unsigned int scale;

    if (type == R_AARCH64_ABS64 || type == R_AARCH64_PREL64) {
        write_u64(patch, type == R_AARCH64_ABS64 ? value : (uint64_t)delta);
        return 0;
    }
    if (type == R_AARCH64_ABS32 || type == R_AARCH64_PREL32) {
        int64_t result = type == R_AARCH64_ABS32 ? (int64_t)value : delta;
        if (result < -2147483648LL || result > 4294967295LL) return "AArch64 relocation is out of range";
        write_u32(patch, (uint32_t)result);
        return 0;
    }
    if (!(flags & SHF_EXECINSTR) || (place & 3ULL)) return "invalid AArch64 instruction relocation site";
    word = read_u32(patch);
    switch (type) {
        case R_AARCH64_CALL26:
        case R_AARCH64_JUMP26:
            if ((word & 0xfc000000U) != (type == R_AARCH64_CALL26 ? 0x94000000U : 0x14000000U))
                return "invalid AArch64 branch instruction";
            if ((value & 3ULL) || delta < -134217728LL || delta >= 134217728LL)
                return "AArch64 branch is unaligned or out of range";
            word = (word & 0xfc000000U) | (((uint32_t)delta >> 2U) & 0x03ffffffU);
            break;
        case R_AARCH64_ADR_PREL_LO21:
        case R_AARCH64_ADR_PREL_PG_HI21:
            if (type == R_AARCH64_ADR_PREL_PG_HI21) {
                if ((word & 0x9f000000U) != 0x90000000U) return "invalid AArch64 ADRP instruction";
                /* ADRP always uses 4 KiB pages, independent of the kernel page size. */
                delta = (int64_t)(value >> 12U) - (int64_t)(place >> 12U);
            } else if ((word & 0x9f000000U) != 0x10000000U) {
                return "invalid AArch64 ADR instruction";
            }
            if (delta < -1048576LL || delta >= 1048576LL) return "AArch64 address is out of range";
            immediate = (uint32_t)delta & 0x1fffffU;
            word = (word & 0x9f00001fU) | ((immediate & 3U) << 29U) | ((immediate >> 2U) << 5U);
            break;
        case R_AARCH64_ADD_ABS_LO12_NC:
            if ((word & 0x7fc00000U) != 0x11000000U) return "invalid AArch64 ADD instruction";
            word = (word & ~0x003ffc00U) | (((uint32_t)value & 0xfffU) << 10U);
            break;
        case R_AARCH64_LDST8_ABS_LO12_NC:
        case R_AARCH64_LDST16_ABS_LO12_NC:
        case R_AARCH64_LDST32_ABS_LO12_NC:
        case R_AARCH64_LDST64_ABS_LO12_NC:
        case R_AARCH64_LDST128_ABS_LO12_NC:
            scale = type == R_AARCH64_LDST8_ABS_LO12_NC ? 0U :
                    type == R_AARCH64_LDST128_ABS_LO12_NC ? 4U : type - R_AARCH64_LDST16_ABS_LO12_NC + 1U;
            if ((word & 0x3b000000U) != 0x39000000U || (word >> 30U) != (scale & 3U) ||
                ((word & 0x04800000U) == 0x04800000U) != (scale == 4U))
                return "invalid AArch64 load/store instruction";
            if (value & ((1ULL << scale) - 1ULL)) return "unaligned AArch64 load/store relocation";
            word = (word & ~0x003ffc00U) | ((((uint32_t)value & 0xfffU) >> scale) << 10U);
            break;
        default:
            return "unsupported AArch64 relocation in object";
    }
    write_u32(patch, word);
    return 0;
}

static int apply_relocation_table(LinkObject *object,
                                  uint64_t rela_offset,
                                  uint64_t rela_size,
                                  uint64_t rela_entsize,
                                  const LinkSection *target,
                                  int static_pie,
                                  unsigned char *output,
                                  char *error_out,
                                  size_t error_size) {
    uint64_t entry_count;
    uint64_t reloc_index;
    uint64_t target_size = target->size;
    uint64_t out_target_offset = target->out_offset;

    if (rela_size == 0) {
        return 0;
    }
    entry_count = rela_size / rela_entsize;
    for (reloc_index = 0; reloc_index < entry_count; ++reloc_index) {
        const unsigned char *reloc = object->file + rela_offset + (reloc_index * rela_entsize);
        uint64_t offset = read_u64(reloc + 0);
        uint64_t info = read_u64(reloc + 8);
        int64_t addend = read_i64(reloc + 16);
        uint32_t symbol_index = (uint32_t)(info >> 32U);
        uint32_t type = (uint32_t)info;
        const unsigned char *symbol = symbol_entry(object, symbol_index);
        uint64_t symbol_addr;
        int64_t relocation_addend;
        uint64_t place_addr;
        uint64_t patch_offset;

        if (symbol == 0) {
            set_link_error(error_out, error_size, "invalid relocation in object", object->path);
            return -1;
        }
        if (type == R_ELF_NONE) {
            continue;
        }
        if (object->machine == EM_X86_64 && type == R_X86_64_REX_GOTPCRELX) {
            /* A static definition has no interposition: mov foo@GOTPCREL(%rip),%reg
               can use the address directly via a same-length lea. */
            unsigned char *code = output + out_target_offset;
            if ((target->flags & SHF_EXECINSTR) == 0ULL || !range_valid(offset, 4ULL, target_size) ||
                offset < 3ULL || addend != -4LL ||
                (code[offset - 3U] != 0x48U && code[offset - 3U] != 0x4cU) ||
                code[offset - 2U] != 0x8bU || (code[offset - 1U] & 0xc7U) != 0x05U) {
                set_link_error(error_out, error_size, "unsupported GOTPCRELX instruction", object->path);
                return -1;
            }
            code[offset - 2U] = 0x8dU;
            type = R_X86_64_PC32;
        }
        if (static_pie) {
            const unsigned char *definition = symbol;
            if (read_u16(symbol + 6) == SHN_UNDEF) {
                const LinkDefinedSymbol *owner = find_defined_symbol(symbol_name(object, symbol));
                if (owner == 0) {
                    set_link_error(error_out, error_size, "undefined symbol", symbol_name(object, symbol));
                    return -1;
                }
                definition = owner->symbol;
            }
            /* AArch64 low-12 fields are unchanged by a page-aligned load bias. */
            if (read_u16(definition + 6) == SHN_ABS ||
                (object->machine == EM_X86_64 && type != R_X86_64_PC32 && type != R_X86_64_PLT32) ||
                (object->machine == EM_AARCH64 && (type == R_AARCH64_ABS64 || type == R_AARCH64_ABS32))) {
                set_link_error(error_out, error_size, "static PIE requires PC-relative references to image symbols", object->path);
                return -1;
            }
        }
        if (object->machine == EM_AARCH64) {
            uint64_t width = type == R_AARCH64_ABS64 || type == R_AARCH64_PREL64 ? 8ULL : 4ULL;
            const char *error;

            if (!range_valid(offset, width, target_size)) {
                set_link_error(error_out, error_size, "invalid AArch64 relocation offset", object->path);
                return -1;
            }
            if (relocation_symbol_value(object, symbol, type, addend, &symbol_addr, &relocation_addend, error_out, error_size) != 0) {
                return -1;
            }
            patch_offset = out_target_offset + offset;
            error = patch_aarch64(output + patch_offset, type, symbol_addr + (uint64_t)relocation_addend,
                                  LINKER_BASE_VADDR + patch_offset, target->flags);
            if (error != 0) {
                set_link_error(error_out, error_size, error, object->path);
                return -1;
            }
        } else if (type == R_X86_64_PC32 || type == R_X86_64_PLT32) {
            int64_t patched;

            if (offset + 4ULL > target_size) {
                set_link_error(error_out, error_size, "invalid relocation in object", object->path);
                return -1;
            }
            if (relocation_symbol_value(object, symbol, type, addend, &symbol_addr, &relocation_addend, error_out, error_size) != 0) {
                return -1;
            }
            place_addr = LINKER_BASE_VADDR + out_target_offset + offset;
            patched = (int64_t)symbol_addr + relocation_addend - (int64_t)place_addr;
            if (patched < -2147483648LL || patched > 2147483647LL) {
                set_link_error(error_out, error_size, "relocation is out of range", object->path);
                return -1;
            }
            patch_offset = out_target_offset + offset;
            write_u32(output + patch_offset, (uint32_t)(int32_t)patched);
        } else if (type == R_X86_64_32 || type == R_X86_64_32S) {
            int64_t patched;

            if (offset + 4ULL > target_size) {
                set_link_error(error_out, error_size, "invalid relocation in object", object->path);
                return -1;
            }
            if (relocation_symbol_value(object, symbol, type, addend, &symbol_addr, &relocation_addend, error_out, error_size) != 0) {
                return -1;
            }
            patched = (int64_t)symbol_addr + relocation_addend;
            if (type == R_X86_64_32 && (patched < 0 || patched > 4294967295LL)) {
                set_link_error(error_out, error_size, "relocation is out of range", object->path);
                return -1;
            }
            if (type == R_X86_64_32S && (patched < -2147483648LL || patched > 2147483647LL)) {
                set_link_error(error_out, error_size, "relocation is out of range", object->path);
                return -1;
            }
            patch_offset = out_target_offset + offset;
            write_u32(output + patch_offset, (uint32_t)(int32_t)patched);
        } else if (type == R_X86_64_64) {
            uint64_t patched;

            if (offset + 8ULL > target_size) {
                set_link_error(error_out, error_size, "invalid relocation in object", object->path);
                return -1;
            }
            if (relocation_symbol_value(object, symbol, type, addend, &symbol_addr, &relocation_addend, error_out, error_size) != 0) {
                return -1;
            }
            patched = (uint64_t)((int64_t)symbol_addr + relocation_addend);
            patch_offset = out_target_offset + offset;
            write_u64(output + patch_offset, patched);
        } else {
            set_link_error(error_out, error_size, "unsupported x86_64 relocation in object", object->path);
            return -1;
        }
    }
    return 0;
}

int apply_relocations(LinkObject *objects, size_t object_count, unsigned char *output, int static_pie, char *error_out, size_t error_size) {
    size_t i;

    for (i = 0; i < object_count; ++i) {
        LinkObject *object = &objects[i];
        size_t rela_index;

        if (!object->live) {
            continue;
        }
        for (rela_index = 0; rela_index < object->rela_section_count; ++rela_index) {
            LinkRelaSection *rela = &object->rela_sections[rela_index];
            LinkSection *target = find_link_section(object, rela->target_index);

            if (target == 0) {
                set_link_error(error_out, error_size, "relocation targets unsupported section", object->path);
                return -1;
            }
            if (!target->live || target->folded) {
                continue;
            }
            if (target->kind == LINK_SECTION_BSS) {
                if (object->machine == EM_AARCH64 && rela->size != 0ULL) {
                    set_link_error(error_out, error_size, "unsupported AArch64 relocation in BSS", object->path);
                    return -1;
                }
                continue;
            }
            if (apply_relocation_table(object, rela->offset, rela->size, rela->entsize, target, static_pie, output, error_out, error_size) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

void count_short_jump_relaxation_candidates(LinkObject *objects, size_t object_count, uint64_t *sites_out, uint64_t *bytes_out) {
    size_t object_index;

    *sites_out = 0ULL;
    *bytes_out = 0ULL;
    for (object_index = 0U; object_index < object_count; ++object_index) {
        LinkObject *object = &objects[object_index];
        size_t rela_index;

        if (!object->live) {
            continue;
        }
        for (rela_index = 0U; rela_index < object->rela_section_count; ++rela_index) {
            const LinkRelaSection *rela = &object->rela_sections[rela_index];
            const LinkSection *target = find_link_section_const(object, rela->target_index);
            uint64_t relocation_count;
            uint64_t relocation_index;

            if (target == 0 || !target->live || target->folded || (target->flags & SHF_EXECINSTR) == 0ULL || rela->entsize == 0ULL) {
                continue;
            }
            relocation_count = rela->size / rela->entsize;
            for (relocation_index = 0ULL; relocation_index < relocation_count; ++relocation_index) {
                const unsigned char *relocation = object->file + rela->offset + relocation_index * rela->entsize;
                uint64_t offset = read_u64(relocation);
                uint64_t info = read_u64(relocation + 8);
                uint32_t type = (uint32_t)info;
                const unsigned char *symbol;
                uint64_t symbol_addr;
                int64_t relocation_addend;
                int64_t patched;
                int64_t short_displacement;
                char ignored_error[64];

                if ((type != R_X86_64_PC32 && type != R_X86_64_PLT32) || offset == 0ULL || offset + 4ULL > target->size ||
                    object->file[target->offset + offset - 1ULL] != 0xe9U) {
                    continue;
                }
                symbol = symbol_entry(object, (uint32_t)(info >> 32U));
                if (symbol == 0 || relocation_symbol_value(object, symbol, type, read_i64(relocation + 16), &symbol_addr,
                                                           &relocation_addend, ignored_error, sizeof(ignored_error)) != 0) {
                    continue;
                }
                patched = (int64_t)symbol_addr + relocation_addend - (int64_t)(LINKER_BASE_VADDR + target->out_offset + offset);
                short_displacement = patched + 3LL;
                if (short_displacement >= -128LL && short_displacement <= 127LL) {
                    *sites_out += 1ULL;
                    *bytes_out += 3ULL;
                }
            }
        }
    }
}

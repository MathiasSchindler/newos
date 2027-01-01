#include "linker_internal.h"

LinkObject linker_objects[LINKER_MAX_OBJECTS];

static const char *linker_entry_symbol(const CompilerLinkerOptions *options) {
    if (options != 0 && options->entry_symbol != 0 && options->entry_symbol[0] != '\0') {
        return options->entry_symbol;
    }
    return "_start";
}

static int link_elf64_static_options(uint16_t machine,
                                     const char *const *object_paths,
                                     size_t object_count,
                                     const char *output_path,
                                     const CompilerLinkerOptions *options,
                                     char *error_out,
                                     size_t error_size) {
    uint64_t text_size;
    uint64_t data_size;
    uint64_t bss_size;
    uint64_t text_file_offset;
    uint64_t data_file_offset;
    uint64_t bss_vaddr_offset;
    uint64_t file_size;
    uint64_t memory_size;
    int has_writable_segment;
    uint64_t header_size;
    uint64_t text_alignment;
    uint64_t data_alignment;
    uint64_t bss_alignment;
    uint64_t page_size = elf_page_size(machine);
    uint64_t entry;
    int start_index;
    int fd;
    size_t loaded_object_count = 0U;
    size_t i;
    unsigned char *output;
    int tiny = options != 0 && options->tiny != 0;
    int static_pie = options != 0 && options->static_pie;
    int gc_sections = options != 0 && options->gc_sections != 0;
    const char *entry_symbol = linker_entry_symbol(options);
    const char *lto_cc = (options != 0 && options->lto_cc != 0 && options->lto_cc[0] != '\0') ? options->lto_cc : 0;
    char lto_prelink_path[COMPILER_PATH_CAPACITY];
    const char *lto_prelink_single[1];
    int did_lto_prelink = 0;
    LinkLtoKind lto_kind = LINK_LTO_NONE;

    if (error_out != 0 && error_size > 0U) {
        error_out[0] = '\0';
    }
    if (static_pie && tiny) {
        set_link_error(error_out, error_size, "--static-pie requires separate code and data", output_path);
        return -1;
    }
#if !COMPILER_LINKER_ENABLE_REPORTING
    if (options != 0 && (options->stats || options->print_gc_sections || (options->map_path != 0 && options->map_path[0] != '\0') || (options->why_live != 0 && options->why_live[0] != '\0'))) {
        set_link_error(error_out, error_size, "linker reporting is not available in this build", output_path);
        return -1;
    }
#endif
    reset_merge_string_pool();
#if COMPILER_LINKER_ENABLE_CONST_MERGE
    reset_merge_const_pool();
#endif
    if (object_count == 0 || object_count > LINKER_MAX_OBJECTS) {
        set_link_error(error_out, error_size, "invalid object count for native linker", "");
        return -1;
    }
    /* Only prelinking needs to discover IR before loading the other inputs. */
    if (lto_cc != 0) {
        size_t out_len;
        for (i = 0; i < object_count && lto_kind == LINK_LTO_NONE; ++i) {
            if (!ends_with_text(object_paths[i], ".a")) {
                unsigned char *probe = 0;
                size_t probe_size = 0;
                char probe_err[256];
                if (read_file_alloc(object_paths[i], LINKER_MAX_OBJECT_SIZE, &probe, &probe_size, probe_err, sizeof(probe_err)) == 0) {
                    lto_kind = detect_lto_ir_kind(probe, probe_size);
                    rt_free(probe);
                }
            }
        }
        if (lto_kind != LINK_LTO_NONE) {
            if (machine != EM_X86_64) {
                set_link_error(error_out, error_size, "LTO prelink is unavailable for ELF64 AArch64", output_path);
                return -1;
            }
            out_len = rt_strlen(output_path);
            if (out_len + 16U >= sizeof(lto_prelink_path)) {
                set_link_error(error_out, error_size, "output path too long for LTO prelink temp file", output_path);
                return -1;
            }
            rt_copy_string(lto_prelink_path, sizeof(lto_prelink_path), output_path);
            rt_copy_string(lto_prelink_path + out_len, sizeof(lto_prelink_path) - out_len, ".lto-prelink.o");
            if (lto_kind == LINK_LTO_GCC) {
                if (run_gcc_lto_prelink(object_paths, object_count, entry_symbol, lto_cc, lto_prelink_path, static_pie, error_out, error_size) != 0) {
                    return -1;
                }
            } else if (run_clang_lto_prelink_elf64_x86_64(object_paths, object_count, entry_symbol, lto_cc, lto_prelink_path, static_pie, error_out, error_size) != 0) {
                return -1;
            }
            lto_prelink_single[0] = lto_prelink_path;
            object_paths = lto_prelink_single;
            object_count = 1U;
            did_lto_prelink = 1;
        }
    }
    for (i = 0; i < object_count; ++i) {
        if (ends_with_text(object_paths[i], ".a")) {
            if (load_archive(object_paths[i], linker_objects, &loaded_object_count, machine, error_out, error_size) != 0) {
                return -1;
            }
        } else {
            if (loaded_object_count >= LINKER_MAX_OBJECTS) {
                set_link_error(error_out, error_size, "too many objects for native linker", object_paths[i]);
                return -1;
            }
            if (load_object(&linker_objects[loaded_object_count], object_paths[i], machine, error_out, error_size) != 0) {
                return -1;
            }
            loaded_object_count += 1U;
        }
    }
    object_count = loaded_object_count;
    if (object_count == 0U) {
        set_link_error(error_out, error_size, "invalid object count for native linker", "");
        return -1;
    }
    if (collect_defined_symbol_owners(linker_objects, object_count, error_out, error_size) != 0) {
        return -1;
    }
    if (gc_sections) {
        /* The newos CRT splits the envp store from the ordinary main trampoline.
           Trace the trampoline first so the store cannot keep its own slot alive. */
        const LinkDefinedSymbol *start = find_defined_symbol(entry_symbol);
        const LinkDefinedSymbol *main_start = find_defined_symbol("__newos_start_main");
        const LinkDefinedSymbol *env = find_defined_symbol("__newos_environ");
        int marked = 0;
        if (machine == EM_X86_64 && start != 0 && main_start != 0 && env != 0 && rt_strcmp(entry_symbol, "_start") == 0 &&
            start->object_index == main_start->object_index && start->object_index == env->object_index) {
            const LinkSection *slot = find_link_section_const(&linker_objects[env->object_index], read_u16(env->symbol + 6));
            if (mark_live_sections(linker_objects, object_count, main_start->name, error_out, error_size) != 0) return -1;
            if (slot != 0 && !slot->live) {
                entry_symbol = main_start->name;
                marked = 1;
            }
        }
        if (!marked && mark_live_sections(linker_objects, object_count, entry_symbol, error_out, error_size) != 0) {
            return -1;
        }
    } else {
        if (mark_live_objects(linker_objects, object_count, entry_symbol, error_out, error_size) != 0) {
            return -1;
        }
        mark_all_sections_in_live_objects(linker_objects, object_count);
    }
    if (merge_string_sections(linker_objects, object_count, error_out, error_size) != 0) {
        return -1;
    }
#if COMPILER_LINKER_ENABLE_CONST_MERGE
    if (options != 0 && options->merge_constants && merge_const_sections(linker_objects, object_count, error_out, error_size) != 0) {
        return -1;
    }
#endif
    if (options != 0 && options->icf_safe) {
        fold_identical_sections(linker_objects, object_count, options->icf_all);
    }

    if (layout_objects(linker_objects,
                       object_count,
                       entry_symbol,
                       options != 0 && options->call_graph_order,
                       options != 0 ? options->symbol_ordering_file : 0,
                       options != 0 ? options->call_graph_profile : 0,
                       &text_size,
                       &data_size,
                       &bss_size,
                       error_out,
                       error_size) != 0) {
        return -1;
    }
    has_writable_segment = data_size != 0 || bss_size != 0;
    header_size = ELF64_EHDR_SIZE + ((uint64_t)((tiny || !has_writable_segment) ? 1U : 2U) * ELF64_PHDR_SIZE);
    if (tiny) {
        header_size -= ELF64_TINY_PHDR_OVERLAP;
    }
    text_alignment = max_live_section_alignment(linker_objects, object_count, LINK_SECTION_TEXT);
    data_alignment = max_live_section_alignment(linker_objects, object_count, LINK_SECTION_DATA);
    bss_alignment = max_live_section_alignment(linker_objects, object_count, LINK_SECTION_BSS);
    if (machine == EM_AARCH64 && static_pie &&
        (text_alignment > page_size || data_alignment > page_size || bss_alignment > page_size)) {
        set_link_error(error_out, error_size, "unsupported AArch64 static PIE section alignment", output_path);
        return -1;
    }
    text_file_offset = align_u64(header_size, tiny ? text_alignment : (text_alignment > 16ULL ? text_alignment : 16ULL));
    if (has_writable_segment) {
        data_file_offset = align_u64(text_file_offset + text_size, tiny || data_alignment > page_size ? data_alignment : page_size);
        bss_vaddr_offset = align_u64(data_file_offset + data_size, bss_alignment > 8ULL ? bss_alignment : 8ULL);
        file_size = data_file_offset + data_size;
        memory_size = bss_vaddr_offset + bss_size;
    } else {
        data_file_offset = text_file_offset + text_size;
        bss_vaddr_offset = data_file_offset;
        file_size = data_file_offset;
        memory_size = file_size;
    }
    if (file_size > LINKER_MAX_OUTPUT || memory_size > LINKER_MAX_MEMORY) {
        set_link_error(error_out, error_size, "linked executable exceeds native linker capacity", output_path);
        return -1;
    }
    output = (unsigned char *)rt_malloc((size_t)file_size);
    if (output == 0) {
        set_link_error(error_out, error_size, "failed to allocate linker output", output_path);
        return -1;
    }
    for (i = 0; i < object_count; ++i) {
        size_t section_index;

        if (!linker_objects[i].live) {
            continue;
        }
        for (section_index = 0; section_index < linker_objects[i].section_count; ++section_index) {
            LinkSection *section = &linker_objects[i].sections[section_index];

            if (section->kind == LINK_SECTION_TEXT) {
                section->out_offset += text_file_offset;
            } else if (section->kind == LINK_SECTION_DATA) {
                section->out_offset += data_file_offset;
            } else if (section->kind == LINK_SECTION_BSS) {
                section->out_offset += bss_vaddr_offset;
            }
        }
    }

    rt_memset(output, 0, (size_t)file_size);
    copy_sections(linker_objects, object_count, output);
    if (collect_globals(linker_objects, object_count, error_out, error_size) != 0) {
        rt_free(output);
        return -1;
    }
    start_index = linker_find_global(entry_symbol);
    if (start_index < 0) {
        set_link_error(error_out, error_size, "undefined entry symbol", entry_symbol);
        rt_free(output);
        return -1;
    }
    entry = linker_globals[start_index].value;
    if (machine == EM_AARCH64) {
        const LinkDefinedSymbol *root = find_defined_symbol(entry_symbol);
        const LinkSection *code = find_link_section_const(&linker_objects[root->object_index], read_u16(root->symbol + 6));
        if (code == 0 || code->kind != LINK_SECTION_TEXT || !(code->flags & SHF_EXECINSTR) ||
            (entry & 3ULL) != 0ULL || !range_valid(read_u64(root->symbol + 8), 4ULL, code->size)) {
            set_link_error(error_out, error_size, "AArch64 entry must be an aligned instruction in executable text", entry_symbol);
            rt_free(output);
            return -1;
        }
    }
    if (static_pie && (entry < LINKER_BASE_VADDR + text_file_offset || entry >= LINKER_BASE_VADDR + text_file_offset + text_size ||
                       read_u16(find_defined_symbol(entry_symbol)->symbol + 6) == SHN_ABS)) {
        set_link_error(error_out, error_size, "static PIE needs a relative text entry", entry_symbol);
        rt_free(output);
        return -1;
    }
    if (apply_relocations(linker_objects, object_count, output, static_pie, error_out, error_size) != 0) {
        rt_free(output);
        return -1;
    }
    file_size = trim_trailing_zero_bytes(output, file_size, (!tiny && has_writable_segment) ? data_file_offset : header_size);
    if (!tiny && has_writable_segment && file_size == data_file_offset) {
        /* A pure zero-fill segment has no file bytes, including alignment padding. */
        file_size = text_file_offset + text_size;
    }
    write_elf_header(output, machine, entry, text_file_offset, text_size, data_file_offset, data_size, bss_size, file_size, memory_size, tiny, static_pie);

    fd = platform_open_write(output_path, 0755U);
    if (fd < 0) {
        set_link_error(error_out, error_size, "failed to open output executable", output_path);
        rt_free(output);
        return -1;
    }
    if (rt_write_all(fd, output, (size_t)file_size) != 0) {
        (void)platform_close(fd);
        set_link_error(error_out, error_size, "failed to write output executable", output_path);
        rt_free(output);
        return -1;
    }
    if (platform_close(fd) != 0) {
        set_link_error(error_out, error_size, "failed to close output executable", output_path);
        rt_free(output);
        return -1;
    }
    rt_free(output);
    (void)platform_change_mode(output_path, 0755U);
#if COMPILER_LINKER_ENABLE_REPORTING
    if (options != 0 && options->map_path != 0 && options->map_path[0] != '\0') {
        if (write_link_map(options->map_path,
                           linker_objects,
                           object_count,
                           output_path,
                           entry_symbol,
                           entry,
                           text_size,
                           data_size,
                           bss_size,
                           file_size,
                           memory_size,
                           tiny,
                           gc_sections,
                           error_out,
                           error_size) != 0) {
            return -1;
        }
    }
    if (options != 0 && options->stats) {
        uint64_t padding_size = text_file_offset - header_size;
        if (has_writable_segment && (tiny || file_size > data_file_offset)) {
            padding_size += data_file_offset - (text_file_offset + text_size);
        }
        if (write_link_stats(1,
                             linker_objects,
                             object_count,
                             text_size,
                             data_size,
                             bss_size,
                             file_size,
                             memory_size,
                             header_size,
                             padding_size,
                             text_file_offset,
                             data_file_offset,
                             tiny,
                             gc_sections,
                             options->call_graph_order,
                             options->symbol_ordering_file != 0 && options->symbol_ordering_file[0] != '\0',
                             options->call_graph_profile != 0 && options->call_graph_profile[0] != '\0',
                             has_writable_segment) != 0) {
            set_link_error(error_out, error_size, "failed to write linker stats", output_path);
            return -1;
        }
    }
    if (options != 0 && options->print_gc_sections) {
        if (write_gc_sections(1, linker_objects, object_count) != 0) {
            set_link_error(error_out, error_size, "failed to write discarded section report", output_path);
            return -1;
        }
    }
    if (options != 0 && options->why_live != 0 && options->why_live[0] != '\0') {
        if (write_why_live(1, linker_objects, object_count, options->why_live) != 0) {
            set_link_error(error_out, error_size, "failed to write why-live report", options->why_live);
            return -1;
        }
    }
#endif
    if (did_lto_prelink) {
        platform_remove_file(lto_prelink_path);
    }
    return 0;
}

int compiler_link_static_options(const char *const *object_paths,
                                 size_t object_count,
                                 const char *output_path,
                                 const CompilerLinkerOptions *options,
                                 char *error_out,
                                 size_t error_size) {
    CompilerLinkerTarget target = options != 0 ? options->target : COMPILER_LINKER_TARGET_ELF64_X86_64;

    if (target == COMPILER_LINKER_TARGET_ELF64_X86_64 || target == COMPILER_LINKER_TARGET_ELF64_AARCH64) {
        uint16_t machine = target == COMPILER_LINKER_TARGET_ELF64_AARCH64 ? EM_AARCH64 : EM_X86_64;
        return link_elf64_static_options(machine, object_paths, object_count, output_path, options, error_out, error_size);
    }
    if (options->static_pie) {
        set_link_error(error_out, error_size, "--static-pie requires ELF64 x86-64 or AArch64", output_path);
        return -1;
    }
    if (target == COMPILER_LINKER_TARGET_MACHO64_AARCH64) {
        return compiler_link_macho64_aarch64_static_options(object_paths, object_count, output_path, options, error_out, error_size);
    }
    if (target == COMPILER_LINKER_TARGET_PE32PLUS_AARCH64) {
        return compiler_link_pe32plus_aarch64_static_options(object_paths, object_count, output_path, options, error_out, error_size);
    }
    set_link_error(error_out, error_size, "unsupported linker target", compiler_linker_target_name(target));
    return -1;
}

int compiler_link_elf64_x86_64_static_options(const char *const *object_paths,
                                              size_t object_count,
                                              const char *output_path,
                                              const CompilerLinkerOptions *options,
                                              char *error_out,
                                              size_t error_size) {
    return link_elf64_static_options(EM_X86_64, object_paths, object_count, output_path, options, error_out, error_size);
}

int compiler_link_elf64_x86_64_static(const char *const *object_paths, size_t object_count, const char *output_path, char *error_out, size_t error_size) {
    return compiler_link_elf64_x86_64_static_options(object_paths, object_count, output_path, 0, error_out, error_size);
}

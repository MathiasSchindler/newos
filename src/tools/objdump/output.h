#ifndef NEWOS_OBJDUMP_OUTPUT_H
#define NEWOS_OBJDUMP_OUTPUT_H

typedef struct {
    ToolOutputBuffer buffer;
    int json;
    int failed;
} DumpOutput;

static void emit_n(DumpOutput *out, const char *s, size_t n) {
    if (!out->failed && tool_output_buffer_write(&out->buffer, s, n) != 0) out->failed = 1;
}

static void emit(DumpOutput *out, const char *s) {
    emit_n(out, s, rt_strlen(s));
}

static void number(DumpOutput *out, Address value) {
    if (!out->failed && tool_output_buffer_write_uint(&out->buffer, value) != 0) out->failed = 1;
}

static const char hex_digits[] = "0123456789abcdef";

static void hex_value(DumpOutput *out, Address value) {
    char buf[18];
    size_t i = sizeof(buf);
    do {
        buf[--i] = hex_digits[value & 15U];
        value >>= 4;
    } while (value);
    buf[--i] = 'x';
    buf[--i] = '0';
    emit_n(out, buf + i, sizeof(buf) - i);
}

/* Object strings are untrusted, including terminal controls and non-UTF-8 names. */
static void emit_name(DumpOutput *out, const char *name) {
    size_t size = rt_strlen(name), start = 0U;
    if (out->json) emit(out, "\"");
    for (size_t i = 0; i < size;) {
        unsigned char ch = (unsigned char)name[i];
        size_t next = i + 1U;
        if (ch >= 128U) {
            unsigned int cp;
            next = i;
            if (!rt_utf8_decode(name, size, &next, &cp)) {
                if (cp >= 0xa0U) {
                    i = next;
                    continue;
                }
                ch = (unsigned char)cp;
            } else next = i + 1U;
        } else if (ch >= ' ' && ch < 127U && (!out->json || (ch != '"' && ch != '\\'))) {
            ++i;
            continue;
        }
        emit_n(out, name + start, i - start);
        if (ch == '"' || ch == '\\') {
            emit(out, "\\");
            emit_n(out, name + i, 1U);
        } else {
            char escape[] = {'\\','u','0','0',hex_digits[ch >> 4],hex_digits[ch & 15U]};
            emit_n(out, escape, sizeof(escape));
        }
        start = i = next;
    }
    emit_n(out, name + start, size - start);
    if (out->json) emit(out, "\"");
}

static void json_begin(DumpOutput *out, const Image *image, const char *event) {
    emit(out, "{\"schema\":\"newos.tool.v1\",\"tool\":\"objdump\",\"stream\":\"stdout\",\"event\":\"");
    emit(out, event);
    emit(out, "\",\"seq\":");
    number(out, tool_json_next_seq());
    emit(out, ",\"data\":{\"file\":");
    emit_name(out, image->path);
    emit(out, ",\"format\":");
    emit_name(out, image->format_name);
}

static void json_uint(DumpOutput *out, const char *field, Address value) {
    emit(out, ",\"");
    emit(out, field);
    emit(out, "\":");
    number(out, value);
}

static void json_string(DumpOutput *out, const char *field, const char *text) {
    emit(out, ",\"");
    emit(out, field);
    emit(out, "\":");
    emit_name(out, text);
}

static void json_end(DumpOutput *out) {
    emit(out, "}}\n");
}

static void file_header(DumpOutput *out, const Image *image) {
    if (out->json) {
        json_begin(out, image, "file_header");
        json_string(out, "architecture", image->architecture);
        json_string(out, "type", image->type);
        json_uint(out, "entry", image->entry);
        json_uint(out, "flags", image->flags);
        if (image->format == MACHO) {
            json_uint(out, "load_commands", image->commands);
            json_uint(out, "slice_offset", image->base);
            json_uint(out, "slice_size", image->length);
        } else if (image->format == PE) {
            json_uint(out, "image_base", image->image_base);
            json_uint(out, "timestamp", image->timestamp);
            json_string(out, "subsystem", pe_subsystem_name(image->subsystem));
        }
        json_end(out);
        return;
    }
    emit(out, "\n");
    emit_name(out, image->path);
    emit(out, "\nfile format ");
    emit(out, image->format_name);
    if (image->format == ELF) {
        emit(out, "-");
        emit(out, image->architecture);
    }
    emit(out, "\narchitecture: ");
    emit(out, image->architecture);
    emit(out, ", type: ");
    emit(out, image->type);
    if (image->format == MACHO) {
        emit(out, "\nload commands: ");
        number(out, image->commands);
        emit(out, ", flags: ");
        hex_value(out, image->flags);
        if (image->base) {
            emit(out, "\nslice offset ");
            hex_value(out, image->base);
            emit(out, ", size ");
            hex_value(out, image->length);
        }
    } else if (image->format == PE && image->subsystem) {
        emit(out, "\nsubsystem: ");
        emit(out, pe_subsystem_name(image->subsystem));
    }
    emit(out, "\nstart address ");
    hex_value(out, image->entry);
    if (image->format == PE) {
        emit(out, ", image base ");
        hex_value(out, image->image_base);
        emit(out, "\ntimestamp: ");
        number(out, image->timestamp);
        emit(out, ", characteristics: ");
        hex_value(out, image->flags);
    }
    emit(out, "\n");
}

static void section_header(DumpOutput *out, const Image *image, unsigned int index) {
    const Section *s = &image->sections[index];
    const char *type = image->format == MACHO ? macho_section_type(s->type) :
                       image->format == ELF ? elf_section_type(s->type) : s->code ? "code" : "data";
    if (out->json) {
        json_begin(out, image, "section");
        json_uint(out, "index", index);
        json_string(out, "name", s->name);
        json_uint(out, "addr", s->address);
        json_uint(out, "offset", s->offset);
        json_uint(out, "size", image->format == PE ? s->bytes : s->size);
        if (image->format == PE) json_uint(out, "virtual_size", s->size);
        json_string(out, "type", type);
        json_uint(out, "flags", s->flags);
        json_end(out);
        return;
    }
    emit(out, "  ");
    number(out, index);
    emit(out, " ");
    emit_name(out, s->name);
    if (image->format == ELF) {
        emit(out, " ");
        emit(out, type);
    }
    if (image->format == PE) {
        emit(out, " vaddr=");
        hex_value(out, s->address - image->image_base);
        emit(out, " vsize=");
        hex_value(out, s->size);
    } else {
        emit(out, " addr=");
        hex_value(out, s->address);
    }
    emit(out, " off=");
    hex_value(out, s->offset);
    emit(out, " size=");
    hex_value(out, image->format == PE ? s->bytes : s->size);
    if (image->format == MACHO) {
        emit(out, " type=");
        emit(out, type);
    }
    if (image->format != ELF) {
        emit(out, " flags=");
        hex_value(out, s->flags);
    }
    emit(out, "\n");
}

static void symbol_row(DumpOutput *out, const Image *image, const Symbol *sym) {
    if (out->json) {
        json_begin(out, image, "symbol");
        json_string(out, "name", sym->name);
        json_uint(out, "value", sym->value);
        json_uint(out, "type", sym->type);
        json_uint(out, "section", sym->section);
        if (image->format == ELF) json_uint(out, "size", sym->size);
        json_end(out);
        return;
    }
    hex_value(out, sym->value);
    if (image->format == MACHO) {
        emit(out, " type=");
        hex_value(out, sym->type);
        emit(out, " sect=");
        number(out, sym->section);
    }
    emit(out, " ");
    emit_name(out, sym->name);
    emit(out, "\n");
}

static void bytes_row(DumpOutput *out, const Image *image, const Section *s, Address addr,
                      const unsigned char *data, size_t size, const Instruction *ins,
                      const char *symbol, int hide_bytes) {
    char bytes[16 * 3];
    size_t used = 0;
    if (!hide_bytes) {
        for (size_t i = 0; i < size; ++i) {
            if (i) bytes[used++] = ' ';
            bytes[used++] = hex_digits[data[i] >> 4];
            bytes[used++] = hex_digits[data[i] & 15U];
        }
        bytes[used] = '\0';
    }
    if (out->json) {
        json_begin(out, image, ins ? "instruction" : "contents");
        json_string(out, "section", s->name);
        json_uint(out, "addr", addr);
        json_uint(out, "size", size);
        if (!hide_bytes) json_string(out, "bytes", bytes);
        if (ins) {
            json_string(out, "architecture", image->architecture);
            json_string(out, "mnemonic", ins->mnemonic);
            json_string(out, "operands", ins->operands);
            if (symbol) json_string(out, "symbol", symbol);
        }
        json_end(out);
        return;
    }
    if (symbol) {
        hex_value(out, addr);
        emit(out, " <");
        emit_name(out, symbol);
        emit(out, ">:\n");
    }
    hex_value(out, addr);
    emit(out, ins ? ":\t" : " ");
    if (!hide_bytes) {
        if (!ins) {
            memset(bytes + used, ' ', 47U - used);
            used = 47U;
        }
        emit_n(out, bytes, used);
        if (ins) emit(out, "\t");
    }
    if (ins) {
        emit(out, ins->mnemonic);
        if (ins->used) {
            emit(out, "\t");
            emit_n(out, ins->operands, ins->used);
        }
    }
    emit(out, "\n");
}

#endif

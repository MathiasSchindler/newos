#include "pdf.h"
#include "runtime.h"
#include "tool_util.h"
#include "tool_pdf_text.h"

typedef struct {
    const PdfObjectSpan *stream;
    unsigned short *codes;
} TextMap;

typedef struct {
    const char *pattern;
    int ignore_case;
    int list_files;
    int quiet;
    int object_number;
    int have_context;
    unsigned int context_chars;
    int multiple;
    const char *path;
    int matched;
    PdfBuffer *output;
    size_t limit;
    int in_text;
    const PdfDocument *document;
    const PdfObjectSpan *page;
    TextMap maps[32];
    unsigned short *codes;
} PdfGrepContext;

#ifndef NEWOS_TOOL_LIBRARY
static void print_usage(void) {
    tool_write_usage("pdfgrep", "[-i] [-l] [-q] [-n] [-C NUM] PATTERN [PDF ...]");
}

static char lower_ascii(char ch) {
    return ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch;
}

static int find_text(const unsigned char *text, size_t text_size, const char *pattern, int ignore_case, size_t *offset_out) {
    size_t pattern_size = rt_strlen(pattern);
    size_t offset;
    size_t index;

    if (pattern_size == 0U) {
        *offset_out = 0U;
        return 1;
    }
    if (pattern_size > text_size) return 0;
    for (offset = 0U; offset + pattern_size <= text_size; ++offset) {
        int same = 1;

        for (index = 0U; index < pattern_size; ++index) {
            char left = (char)text[offset + index];
            char right = pattern[index];

            if (ignore_case) {
                left = lower_ascii(left);
                right = lower_ascii(right);
            }
            if (left != right) {
                same = 0;
                break;
            }
        }
        if (same) {
            *offset_out = offset;
            return 1;
        }
    }
    return 0;
}

static int parse_context_count(const char *text, unsigned int *value_out) {
    unsigned long long value;

    if (text == 0 || rt_parse_uint(text, &value) != 0 || value > 4294967295ULL) return -1;
    *value_out = (unsigned int)value;
    return 0;
}

static int starts_with(const char *text, const char *prefix) {
    size_t length = rt_strlen(prefix);

    return rt_strncmp(text, prefix, length) == 0;
}

#endif
static int append_pending_byte(PdfBuffer *pending, unsigned int value) {
    if (pending->size + 1U < pending->size) return -1;
    if (pending->size + 1U > pending->capacity && tool_byte_buffer_reserve(pending, pending->size + 1U) != 0) return -1;
    pending->data[pending->size++] = (unsigned char)(value & 0xffU);
    return 0;
}

static size_t append_literal(const unsigned char *data, size_t size, size_t offset, PdfBuffer *pending) {
    int depth = 1;

    offset += 1U;
    while (offset < size && depth > 0) {
        unsigned char ch = data[offset++];

        if (ch == (unsigned char)'\\') {
            unsigned int octal = 0U;
            int octal_digits = 0;

            if (offset >= size) break;
            ch = data[offset++];
            if (ch >= (unsigned char)'0' && ch <= (unsigned char)'7') {
                octal = (unsigned int)(ch - (unsigned char)'0');
                octal_digits = 1;
                while (offset < size && octal_digits < 3 && data[offset] >= (unsigned char)'0' && data[offset] <= (unsigned char)'7') {
                    octal = octal * 8U + (unsigned int)(data[offset] - (unsigned char)'0');
                    offset += 1U;
                    octal_digits += 1;
                }
                ch = (unsigned char)(octal & 0xffU);
            } else if (ch == (unsigned char)'n') ch = (unsigned char)'\n';
            else if (ch == (unsigned char)'r') ch = (unsigned char)'\r';
            else if (ch == (unsigned char)'t') ch = (unsigned char)'\t';
            else if (ch == (unsigned char)'b') ch = 8U;
            else if (ch == (unsigned char)'f') ch = 12U;
            else if (ch == (unsigned char)'\r') {
                if (offset < size && data[offset] == (unsigned char)'\n') offset += 1U;
                continue;
            } else if (ch == (unsigned char)'\n') {
                continue;
            }
            if (append_pending_byte(pending, ch)) return (size_t)-1;
        } else {
            if (ch == (unsigned char)'(') depth += 1;
            if (ch == (unsigned char)')') depth -= 1;
            if (depth > 0 && append_pending_byte(pending, ch)) return (size_t)-1;
        }
    }
    return offset;
}

static size_t append_hex_string(const unsigned char *data, size_t size, size_t offset, PdfBuffer *pending) {
    int high = -1;

    offset += 1U;
    while (offset < size && data[offset] != (unsigned char)'>') {
        int value;

        if (pdf_is_space(data[offset])) {
            offset += 1U;
            continue;
        }
        value = tool_hex_value(data[offset]);
        if (value < 0) break;
        if (high < 0) high = value;
        else {
            unsigned char ch = (unsigned char)((high << 4) | value);
            if (append_pending_byte(pending, ch)) return (size_t)-1;
            high = -1;
        }
        offset += 1U;
    }
    if (high >= 0) {
        unsigned char ch = (unsigned char)(high << 4);
        if (append_pending_byte(pending, ch)) return (size_t)-1;
    }
    if (offset < size && data[offset] == (unsigned char)'>') offset += 1U;
    return offset;
}

static int token_is_text_show(const unsigned char *data, size_t start, size_t end) {
    size_t length = end - start;

    return (length == 2U && data[start] == (unsigned char)'T' && (data[start + 1U] == (unsigned char)'j' || data[start + 1U] == (unsigned char)'J'));
}

static int token_is_text_scope(const unsigned char *data, size_t start, size_t end) {
    size_t length = end - start;

    return (length == 2U && (data[start] == (unsigned char)'B' || data[start] == (unsigned char)'E') && data[start + 1U] == (unsigned char)'T');
}

static int hex16(const unsigned char *p, size_t n, size_t *offset, unsigned int *out) {
    size_t i = pdf_skip_ws(p,n,*offset);
    if (n-i < 6 || p[i] != '<' || p[i+5] != '>') return -1;
    *out = 0;
    for (int j = 1; j <= 4; ++j) {
        int v = tool_hex_value(p[i+j]);
        if (v < 0) return -1;
        *out = *out * 16 + (unsigned int)v;
    }
    *offset = i+6;
    return 0;
}

/* Two-byte CID fonts with BMP bfchar and sequential bfrange mappings. */
static int read_map(TextMap *map, const unsigned char *p, size_t n) {
    size_t i = 0;
    unsigned int remaining = 65536;
    while (i < n) {
        int range = pdf_keyword_at(p,n,i,"beginbfrange");
        if (!range && !pdf_keyword_at(p,n,i,"beginbfchar")) { ++i; continue; }
        i += range ? 12 : 11;
        for (;;) {
            unsigned int lo, hi, cp;
            if (hex16(p,n,&i,&lo)) break;
            hi = lo;
            if ((range && hex16(p,n,&i,&hi)) || hex16(p,n,&i,&cp)) break;
            if (hi < lo || hi-lo >= remaining || cp+hi-lo > 65535) return -1;
            remaining -= hi-lo+1;
            if (!map->codes) {
                map->codes = rt_malloc_array(65536,sizeof(*map->codes));
                if (!map->codes) return -1;
                rt_memset(map->codes,0,65536*sizeof(*map->codes));
            }
            for (unsigned int code = lo; code <= hi; ++code) map->codes[code] = (unsigned short)cp++;
        }
    }
    return 0;
}

static int select_font(PdfGrepContext *ctx, const char *name) {
    ctx->codes = 0;
    const PdfObjectSpan *ref = pdf_font_unicode_map(ctx->document,ctx->page,name);
    if (!ref) return 0;
    for (size_t i = 0; i < sizeof(ctx->maps)/sizeof(ctx->maps[0]); ++i) {
        TextMap *map = &ctx->maps[i];
        if (!map->stream) {
            PdfBuffer stream = {0};
            map->stream = ref;
            int rc = pdf_object_stream_data(ctx->document,ref,1,&stream);
            if (!rc) rc = stream.size > 1024U*1024U ? -1 : read_map(map,stream.data,stream.size);
            pdf_buffer_free(&stream);
            if (rc) return -1;
        }
        if (map->stream == ref) {
            ctx->codes = map->codes;
            return 0;
        }
    }
    return -1;
}

static int emit_pending(PdfGrepContext *context, const PdfObjectSpan *object, PdfBuffer *pending) {
    if (context->output) {
        PdfBuffer *out = context->output;
        for (size_t i = 0; context->in_text && i < pending->size; ++i) {
            unsigned char byte = pending->data[i];
            unsigned int cp = byte < 32 || byte == 127 ? ' ' : rt_windows_1252_decode(byte);
            if (context->codes) {
                if (++i >= pending->size) return -1;
                cp = context->codes[byte*256U + pending->data[i]];
                if (cp < 32 || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
            }
            char encoded[4];
            size_t length;
            if (cp == ' ' && (!out->size || out->data[out->size - 1] == ' ')) continue;
            if (rt_utf8_encode(cp, encoded, sizeof(encoded), &length) ||
                length > context->limit - out->size || tool_byte_buffer_append(out, encoded, length)) return -1;
        }
        pending->size = 0;
        return 0;
    }
#ifndef NEWOS_TOOL_LIBRARY
    size_t match_offset = 0U;
    size_t pattern_size = rt_strlen(context->pattern);

    if (pending->size == 0U) return 0;
    if (!find_text(pending->data, pending->size, context->pattern, context->ignore_case, &match_offset)) {
        pending->size = 0U;
        if (pending->data != 0) pending->data[0] = 0U;
        return 0;
    }
    context->matched = 1;
    if (!context->quiet && !context->list_files) {
        if (context->multiple) {
            rt_write_cstr(1, context->path ? context->path : "stdin");
            rt_write_char(1, ':');
        }
        if (context->object_number) {
            rt_write_uint(1, object->number);
            rt_write_char(1, ':');
        }
        if (context->have_context) {
            size_t start = match_offset > (size_t)context->context_chars ? match_offset - (size_t)context->context_chars : 0U;
            size_t end = match_offset + pattern_size;

            if (end < match_offset) end = pending->size;
            if (pending->size - end > (size_t)context->context_chars) end += (size_t)context->context_chars;
            else end = pending->size;
            if (start != 0U) rt_write_cstr(1, "...");
            (void)rt_write_all(1, pending->data + start, end - start);
            if (end != pending->size) rt_write_cstr(1, "...");
        } else {
            (void)rt_write_all(1, pending->data, pending->size);
        }
        rt_write_char(1, '\n');
    }
    pending->size = 0U;
    if (pending->data != 0) pending->data[0] = 0U;
    return context->quiet || context->list_files ? 1 : 0;
#else
    (void)object;
    return -1;
#endif
}

static int scan_text_stream(PdfGrepContext *context, const PdfObjectSpan *object, const unsigned char *data, size_t size) {
    PdfBuffer pending;
    size_t offset = 0U;
    int stop = 0;
    char font[PDF_NAME_CAPACITY] = {0};

    pdf_buffer_init(&pending);
    context->in_text = 0;
    context->codes = 0;
    while (offset < size && !stop) {
        if (pdf_is_space(data[offset])) {
            offset += 1U;
        } else if (data[offset] == (unsigned char)'%') {
            while (offset < size && data[offset] != (unsigned char)'\n' && data[offset] != (unsigned char)'\r') offset += 1U;
        } else if (data[offset] == (unsigned char)'(') {
            offset = append_literal(data, size, offset, &pending);
        } else if (data[offset] == (unsigned char)'<' && offset + 1U < size && data[offset + 1U] != (unsigned char)'<') {
            offset = append_hex_string(data, size, offset, &pending);
        } else if (data[offset] == (unsigned char)'/') {
            size_t start = offset;
            offset += 1U;
            while (offset < size && !pdf_is_delim(data[offset])) offset += 1U;
            if (context->output && offset-start < sizeof(font)) {
                memcpy(font,data+start,offset-start);
                font[offset-start] = 0;
            }
        } else if (data[offset] == (unsigned char)'\'' || data[offset] == (unsigned char)'"') {
            stop = emit_pending(context, object, &pending);
            offset += 1U;
        } else if (pdf_is_delim(data[offset])) {
            offset += 1U;
        } else {
            size_t start = offset;

            while (offset < size && !pdf_is_delim(data[offset])) offset += 1U;
            if (context->output && ((offset-start == 3 && !memcmp(data+start,"BDC",3)) ||
                                    (offset-start == 2 && !memcmp(data+start,"DP",2)))) {
                /* Property strings such as /Lang (en-GB) are not text operands. */
                pending.size = 0;
            } else if (context->output && offset-start == 2 && data[start] == 'T' && data[start+1] == 'f') {
                if (select_font(context,font)) stop = -1;
            } else if (token_is_text_show(data, start, offset)) {
                stop = emit_pending(context, object, &pending);
            } else if (token_is_text_scope(data, start, offset)) {
                context->in_text = data[start] == 'B';
                pending.size = 0U;
                if (pending.data != 0) pending.data[0] = 0U;
            }
        }
    }
    if (offset == (size_t)-1) stop = -1;
    pdf_buffer_free(&pending);
    return stop;
}

int tool_pdf_simple_text(const unsigned char *data, size_t size, PdfBuffer *out, size_t limit) {
    PdfDocument document;
    PdfGrepContext context = {0};
    size_t budget = 128U * 1024U * 1024U;
    int result = -1;
    if (!limit || out->size) return -1;
    int parsed = pdf_document_parse_for_text(data, size, &document);
    if (parsed) return parsed;
    context.output = out;
    context.limit = limit;
    context.document = &document;
    for (size_t i = 0; i < document.objects_len; ++i) {
        PdfObjectSpan *object = &document.objects[i];
        PdfBuffer stream = {0};
        if (object->owned_data || object->stream_offset >= document.size ||
            (object->type[0] && rt_strcmp(object->subtype, "Form"))) continue;
        context.page = pdf_content_page(&document,object);
        if (!context.page && document.pages_len && rt_strcmp(object->subtype,"Form")) continue;
        if (!pdf_object_stream_data(&document, object, 1, &stream)) {
            size_t before = out->size;
            if (stream.size > budget || scan_text_stream(&context, object, stream.data, stream.size) ||
                (out->size != before && (out->size == limit || tool_byte_buffer_append_char(out, '\n')))) {
                result = PDF_TEXT_STREAM_ERROR;
                pdf_buffer_free(&stream);
                goto done;
            }
            budget -= stream.size;
        }
        pdf_buffer_free(&stream);
    }
    result = out->size ? tool_byte_buffer_terminate(out) : PDF_TEXT_EMPTY;
done:
    for (size_t i = 0; i < sizeof(context.maps)/sizeof(context.maps[0]); ++i) rt_free(context.maps[i].codes);
    pdf_document_free(&document);
    return result;
}

#ifndef NEWOS_TOOL_LIBRARY
static int process_path(const char *path, PdfGrepContext *context) {
    unsigned char *data;
    size_t size;
    PdfDocument document;
    size_t index;

    if (tool_read_all_input(path, &data, &size) != 0) return 2;
    if (pdf_document_scan_with_options(data, size, &document, 0U) != 0) {
        tool_write_error("pdfgrep", "not a readable PDF: ", path ? path : "stdin");
        rt_free(data);
        return 2;
    }
    context->path = path;
    context->matched = 0;
    for (index = 0U; index < document.objects_len; ++index) {
        PdfObjectSpan *object = &document.objects[index];
        PdfBuffer stream;
        int result;

        if (object->stream_offset >= document.size) continue;
        pdf_buffer_init(&stream);
        result = pdf_object_stream_data(&document, object, 1, &stream);
        if (result == 0) {
            int scan = scan_text_stream(context, object, stream.data, stream.size);
            if (scan) {
                pdf_buffer_free(&stream);
                if (scan < 0) {
                    tool_write_error("pdfgrep", "cannot allocate text buffer: ", path ? path : "stdin");
                    pdf_document_free(&document);
                    rt_free(data);
                    return 2;
                }
                break;
            }
        }
        pdf_buffer_free(&stream);
    }
    if (context->matched && context->list_files && !context->quiet) rt_write_line(1, path ? path : "stdin");
    pdf_document_free(&document);
    rt_free(data);
    return context->matched ? 0 : 1;
}

int main(int argc, char **argv) {
    PdfGrepContext context;
    int index;
    int first_path;
    int status = 1;
    int had_error = 0;
    int path_count;

    rt_memset(&context, 0, sizeof(context));
    context.object_number = 1;
    for (index = 1; index < argc; ++index) {
        const char *arg = argv[index];

        if (rt_strcmp(arg, "--") == 0) {
            index += 1;
            break;
        }
        if (rt_strcmp(arg, "-h") == 0 || rt_strcmp(arg, "--help") == 0) {
            print_usage();
            return 0;
        }
        if (rt_strcmp(arg, "-i") == 0 || rt_strcmp(arg, "--ignore-case") == 0) context.ignore_case = 1;
        else if (rt_strcmp(arg, "-l") == 0 || rt_strcmp(arg, "--files-with-matches") == 0) context.list_files = 1;
        else if (rt_strcmp(arg, "-q") == 0 || rt_strcmp(arg, "--quiet") == 0) context.quiet = 1;
        else if (rt_strcmp(arg, "-n") == 0 || rt_strcmp(arg, "--object-number") == 0) context.object_number = 1;
        else if (rt_strcmp(arg, "-C") == 0 || rt_strcmp(arg, "--context") == 0) {
            if (index + 1 >= argc || parse_context_count(argv[index + 1], &context.context_chars) != 0) {
                tool_write_error("pdfgrep", "invalid context count: ", index + 1 < argc ? argv[index + 1] : "");
                print_usage();
                return 2;
            }
            context.have_context = 1;
            index += 1;
        } else if (starts_with(arg, "--context=")) {
            if (parse_context_count(arg + 10, &context.context_chars) != 0) {
                tool_write_error("pdfgrep", "invalid context count: ", arg + 10);
                print_usage();
                return 2;
            }
            context.have_context = 1;
        }
        else if (arg[0] == '-' && rt_strcmp(arg, "-") != 0) {
            tool_write_error("pdfgrep", "unknown option: ", arg);
            print_usage();
            return 2;
        } else {
            break;
        }
    }
    if (index >= argc) {
        print_usage();
        return 2;
    }
    context.pattern = argv[index++];
    first_path = index;
    path_count = argc - first_path;
    context.multiple = path_count > 1;
    if (path_count == 0) return process_path(0, &context);
    for (index = first_path; index < argc; ++index) {
        int result = process_path(argv[index], &context);

        if (result == 0) status = 0;
        else if (result == 2) had_error = 1;
    }
    return had_error ? 2 : status;
}
#endif

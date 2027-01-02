#include "preprocessor.h"

#include "platform.h"
#include "runtime.h"
#include "source.h"
#include "tool_util.h"

#define COMPILER_MAX_PREPROCESS_DEPTH 32
#define COMPILER_MAX_LINE_LENGTH 4096
#define COMPILER_MAX_CONDITIONAL_DEPTH 64

typedef struct {
    int parent_active;
    int current_active;
    int branch_taken;
} CompilerConditionalFrame;

typedef struct {
    CompilerPreprocessor *preprocessor;
    const char *cursor;
    int depth;
} PreprocessorExprParser;

/* A lexical summary of one unmodified, newline-terminated source line. */
struct CompilerPlainLine {
    unsigned long long initials;
    size_t length;
};

/* 1 may continue an identifier; 2 may also start one. */
static const unsigned char identifier_class[256] = {
    ['0'] = 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    ['A'] = 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    ['N'] = 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    ['_'] = 2,
    ['a'] = 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    ['n'] = 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2
};

static int is_identifier_start(char ch) {
    return identifier_class[(unsigned char)ch] == 2;
}

static int is_identifier_continue(char ch) {
    return identifier_class[(unsigned char)ch] != 0;
}

static size_t text_length(const char *text) {
    return rt_strlen(text);
}

static void set_error(CompilerPreprocessor *preprocessor, const char *path, unsigned long long line, const char *message) {
    rt_copy_string(preprocessor->error_path, sizeof(preprocessor->error_path), path != 0 ? path : "");
    preprocessor->error_line = line;
    rt_copy_string(preprocessor->error_message, sizeof(preprocessor->error_message), message != 0 ? message : "preprocessor error");
}

static int append_char(CompilerSource *source_out, size_t *offset, char ch) {
    if (*offset + 1 >= sizeof(source_out->data)) {
        return -1;
    }

    source_out->data[*offset] = ch;
    *offset += 1;
    source_out->data[*offset] = '\0';
    return 0;
}

static int append_span(CompilerSource *source_out, size_t *offset, const char *text, size_t length) {
    if (length == 0) {
        return 0;
    }
    if (*offset + length >= sizeof(source_out->data)) {
        return -1;
    }

    memcpy(source_out->data + *offset, text, length);
    *offset += length;
    source_out->data[*offset] = '\0';
    return 0;
}

static int append_text_to_buffer(char *buffer, size_t buffer_size, size_t *offset, const char *text) {
    size_t length = text_length(text);

    if (*offset + length >= buffer_size) {
        return -1;
    }

    memcpy(buffer + *offset, text, length);
    *offset += length;
    buffer[*offset] = '\0';
    return 0;
}

static int build_replacement1(char *buffer,
                              size_t buffer_size,
                              const char *prefix,
                              const char *arg,
                              const char *suffix) {
    size_t offset = 0;

    if (buffer_size == 0) {
        return -1;
    }
    buffer[0] = '\0';

    return append_text_to_buffer(buffer, buffer_size, &offset, prefix) == 0 &&
           append_text_to_buffer(buffer, buffer_size, &offset, arg) == 0 &&
           append_text_to_buffer(buffer, buffer_size, &offset, suffix) == 0 ? 0 : -1;
}

static int build_replacement2(char *buffer,
                              size_t buffer_size,
                              const char *prefix,
                              const char *arg0,
                              const char *middle,
                              const char *arg1,
                              const char *suffix) {
    size_t offset = 0;

    if (buffer_size == 0) {
        return -1;
    }
    buffer[0] = '\0';

    return append_text_to_buffer(buffer, buffer_size, &offset, prefix) == 0 &&
           append_text_to_buffer(buffer, buffer_size, &offset, arg0) == 0 &&
           append_text_to_buffer(buffer, buffer_size, &offset, middle) == 0 &&
           append_text_to_buffer(buffer, buffer_size, &offset, arg1) == 0 &&
           append_text_to_buffer(buffer, buffer_size, &offset, suffix) == 0 ? 0 : -1;
}

static const char *skip_spaces(const char *text) {
    while (*text == ' ' || *text == '\t') {
        text += 1;
    }
    return text;
}

static void trim_trailing_spaces(char *text) {
    size_t length = text_length(text);

    while (length > 0 && (text[length - 1] == ' ' || text[length - 1] == '\t')) {
        text[length - 1] = '\0';
        length -= 1;
    }
}

static int path_exists(const char *path) {
    int fd;
    if (compiler_source_cache_lookup(path) != 0) {
        return 1;
    }
    fd = platform_open_read(path);
    if (fd < 0) {
        return 0;
    }
    (void)platform_close(fd);
    return 1;
}

static void get_directory_name(const char *path, char *buffer, size_t buffer_size) {
    size_t length = text_length(path);
    size_t i;

    if (length == 0 || length + 1 > buffer_size) {
        rt_copy_string(buffer, buffer_size, ".");
        return;
    }

    rt_copy_string(buffer, buffer_size, path);
    for (i = length; i > 0; --i) {
        if (buffer[i - 1] == '/') {
            if (i == 1) {
                buffer[1] = '\0';
            } else {
                buffer[i - 1] = '\0';
            }
            return;
        }
    }

    rt_copy_string(buffer, buffer_size, ".");
}

static int names_equal(const char *lhs, const char *rhs) {
    size_t i = 0;
    while (lhs[i] != '\0' && rhs[i] != '\0') {
        if (lhs[i] != rhs[i]) {
            return 0;
        }
        i += 1;
    }
    return lhs[i] == rhs[i];
}

static int expand_text(
    CompilerPreprocessor *preprocessor,
    const char *input,
    CompilerSource *source_out,
    size_t *offset,
    int depth,
    int *in_block_comment,
    struct CompilerPlainLine *plain
);

static unsigned long long initial_bit(char ch) {
    return 1ULL << ((unsigned int)ch & 63U);
}

static size_t macro_bucket(const CompilerPreprocessor *preprocessor, const char *name, size_t length) {
    unsigned int hash = 2166136261U;
    size_t bucket;
    size_t i;

    for (i = 0; i < length; ++i) {
        hash ^= (unsigned int)(unsigned char)name[i];
        hash *= 16777619U;
    }
    bucket = (size_t)(hash & (unsigned int)(COMPILER_MACRO_INDEX_CAPACITY - 1U));

    /* At most COMPILER_MAX_MACROS slots are occupied, including #undef holes. */
    while (preprocessor->macro_index[bucket] != 0U) {
        const CompilerMacro *macro = &preprocessor->macros[preprocessor->macro_index[bucket] - 1U];
        if (macro->defined && length < sizeof(macro->name) &&
            rt_strncmp(macro->name, name, length) == 0 && macro->name[length] == '\0') {
            break;
        }
        bucket = (bucket + 1U) & (COMPILER_MACRO_INDEX_CAPACITY - 1U);
    }
    return bucket;
}

static int find_macro_span(const CompilerPreprocessor *preprocessor, const char *name, size_t length) {
    return (int)preprocessor->macro_index[macro_bucket(preprocessor, name, length)] - 1;
}

static int find_macro(const CompilerPreprocessor *preprocessor, const char *name) {
    return find_macro_span(preprocessor, name, text_length(name));
}

static void copy_trimmed_slice(const char *start, size_t length, char *buffer, size_t buffer_size) {
    while (length > 0 && (*start == ' ' || *start == '\t')) {
        start += 1;
        length -= 1U;
    }
    while (length > 0 && (start[length - 1] == ' ' || start[length - 1] == '\t')) {
        length -= 1U;
    }
    if (length + 1U > buffer_size) {
        length = buffer_size - 1U;
    }
    memcpy(buffer, start, length);
    buffer[length] = '\0';
}

static int parse_macro_arguments(const char *input,
                                 size_t open_paren,
                                 size_t *end_out,
                                 char args[][COMPILER_MAX_LINE_LENGTH],
                                 size_t max_args,
                                 size_t *arg_count_out) {
    size_t i = open_paren + 1U;
    size_t arg_start = i;
    size_t arg_count = 0;
    int depth = 1;
    int in_string = 0;
    int in_char = 0;

    while (input[i] != '\0') {
        if ((in_string || in_char) && input[i] == '\\' && input[i + 1] != '\0') {
            i += 2U;
            continue;
        }
        if (!in_char && input[i] == '"') {
            in_string = !in_string;
            i += 1U;
            continue;
        }
        if (!in_string && input[i] == '\'') {
            in_char = !in_char;
            i += 1U;
            continue;
        }
        if (!in_string && !in_char) {
            if (input[i] == '(') {
                depth += 1;
            } else if (input[i] == ')') {
                depth -= 1;
                if (depth == 0) {
                    if (arg_count < max_args) {
                        copy_trimmed_slice(input + arg_start, i - arg_start, args[arg_count], COMPILER_MAX_LINE_LENGTH);
                    }
                    *arg_count_out = (arg_count == 0 && i == arg_start) ? 0U : (arg_count + 1U);
                    *end_out = i + 1U;
                    return 0;
                }
            } else if (input[i] == ',' && depth == 1) {
                if (arg_count >= max_args) {
                    return -1;
                }
                copy_trimmed_slice(input + arg_start, i - arg_start, args[arg_count], COMPILER_MAX_LINE_LENGTH);
                arg_count += 1U;
                arg_start = i + 1U;
            }
        }
        i += 1U;
    }

    return -1;
}

static int substitute_macro_parameter(const CompilerMacro *macro,
                                      char args[][COMPILER_MAX_LINE_LENGTH],
                                      size_t arg_count,
                                      char *buffer,
                                      size_t buffer_size) {
    size_t in = 0;
    size_t out = 0;

    while (macro->value[in] != '\0' && out + 1U < buffer_size) {
        if (macro->value[in] == '#' && macro->value[in + 1U] == '#') {
            while (out > 0U &&
                   (buffer[out - 1U] == ' ' || buffer[out - 1U] == '\t' ||
                    buffer[out - 1U] == '\r' || buffer[out - 1U] == '\n')) {
                out -= 1U;
            }
            in += 2U;
            while (macro->value[in] == ' ' || macro->value[in] == '\t' ||
                   macro->value[in] == '\r' || macro->value[in] == '\n') {
                in += 1U;
            }
            continue;
        }
        if (is_identifier_start(macro->value[in])) {
            char identifier[COMPILER_MACRO_NAME_CAPACITY];
            size_t length = 0;
            size_t start = in;

            while (is_identifier_continue(macro->value[in]) && length + 1U < sizeof(identifier)) {
                identifier[length++] = macro->value[in++];
            }
            identifier[length] = '\0';

            {
                size_t arg_index = 0;
                size_t parameter_index;
                int matched = 0;

                for (parameter_index = 0U; parameter_index < macro->parameter_count && parameter_index < arg_count; ++parameter_index) {
                    if (names_equal(identifier, macro->parameter_names[parameter_index])) {
                        matched = 1;
                        break;
                    }
                }

                if (matched) {
                    while (args[parameter_index][arg_index] != '\0' && out + 1U < buffer_size) {
                        buffer[out++] = args[parameter_index][arg_index++];
                    }
                } else {
                    while (start < in && out + 1U < buffer_size) {
                        buffer[out++] = macro->value[start++];
                    }
                }
            }
            continue;
        }

        buffer[out++] = macro->value[in++];
    }

    buffer[out] = '\0';
    return macro->value[in] == '\0' ? 0 : -1;
}

static int has_builtin(const CompilerPreprocessor *pp, const char *name) {
    if (names_equal(name, "__builtin_memcpy") || names_equal(name, "__builtin_memset")) return 1;
    return find_macro(pp, "__aarch64__") >= 0 &&
           (names_equal(name, "__builtin_clz") || names_equal(name, "__builtin_ctzll") ||
            names_equal(name, "__builtin_bswap64"));
}

static int try_expand_builtin_macro(CompilerPreprocessor *preprocessor,
                                    const char *input,
                                    size_t *index_inout,
                                    CompilerSource *source_out,
                                    size_t *offset,
                                    int depth,
                                    int *in_block_comment) {
    char name[COMPILER_MACRO_NAME_CAPACITY];
    char args[2][COMPILER_MAX_LINE_LENGTH];
    char replacement[COMPILER_MAX_LINE_LENGTH];
    size_t i = *index_inout;
    size_t name_length = 0;
    size_t cursor;
    size_t end = 0;
    size_t arg_count = 0;
    int nested_block_comment = 0;

    while (is_identifier_continue(input[i]) && name_length + 1U < sizeof(name)) {
        name[name_length++] = input[i++];
    }
    name[name_length] = '\0';

    cursor = i;
    while (input[cursor] == ' ' || input[cursor] == '\t') {
        cursor += 1U;
    }
    if (input[cursor] != '(' || parse_macro_arguments(input, cursor, &end, args, sizeof(args) / sizeof(args[0]), &arg_count) != 0) {
        return 0;
    }

    replacement[0] = '\0';
    if (arg_count == 1U) {
        if (names_equal(name, "__has_builtin")) {
            rt_copy_string(replacement, sizeof(replacement), has_builtin(preprocessor, args[0]) ? "1" : "0");
        } else if (names_equal(name, "WIFEXITED")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0x7f) == 0)") != 0) {
                return -1;
            }
        } else if (names_equal(name, "WEXITSTATUS")) {
            if (build_replacement1(replacement, sizeof(replacement), "(((((", args[0], ")) >> 8) & 0xff))") != 0) {
                return -1;
            }
        } else if (names_equal(name, "WIFSIGNALED")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((((", args[0], ")) & 0x7f) + 1) >= 2))") != 0) {
                return -1;
            }
        } else if (names_equal(name, "WTERMSIG")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0x7f))") != 0) {
                return -1;
            }
        } else if (names_equal(name, "S_ISDIR")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0xF000) == 0x4000)") != 0) {
                return -1;
            }
        } else if (names_equal(name, "S_ISLNK")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0xF000) == 0xA000)") != 0) {
                return -1;
            }
        } else if (names_equal(name, "S_ISCHR")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0xF000) == 0x2000)") != 0) {
                return -1;
            }
        } else if (names_equal(name, "S_ISBLK")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0xF000) == 0x6000)") != 0) {
                return -1;
            }
        } else if (names_equal(name, "S_ISFIFO")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0xF000) == 0x1000)") != 0) {
                return -1;
            }
        } else if (names_equal(name, "S_ISSOCK")) {
            if (build_replacement1(replacement, sizeof(replacement), "((((", args[0], ")) & 0xF000) == 0xC000)") != 0) {
                return -1;
            }
        } else if (names_equal(name, "FD_ZERO")) {
            if (build_replacement1(replacement, sizeof(replacement), "posix_fd_zero((void *)(", args[0], "))") != 0) {
                return -1;
            }
        }
    } else if (arg_count == 2U) {
        if (names_equal(name, "FD_SET")) {
            if (build_replacement2(replacement, sizeof(replacement), "posix_fd_set_bit((void *)(", args[1], "), (", args[0], "))") != 0) {
                return -1;
            }
        } else if (names_equal(name, "FD_ISSET")) {
            if (build_replacement2(replacement, sizeof(replacement), "posix_fd_is_set_bit((const void *)(", args[1], "), (", args[0], "))") != 0) {
                return -1;
            }
        }
    }

    if (replacement[0] == '\0') {
        return 0;
    }

    *index_inout = end;
    if (expand_text(preprocessor, replacement, source_out, offset, depth + 1, &nested_block_comment, 0) != 0) {
        return -1;
    }
    (void)in_block_comment;
    return 1;
}

static int could_be_builtin_macro(const char *input, size_t index) {
    char first = input[index];

    if (first == '_') return !rt_strncmp(input + index, "__has_builtin", 13);
    if (first == 'W') {
        return (input[index + 1U] == 'I' || input[index + 1U] == 'E' || input[index + 1U] == 'T');
    }
    if (first == 'S') {
        return input[index + 1U] == '_';
    }
    if (first == 'F') {
        return input[index + 1U] == 'D' && input[index + 2U] == '_';
    }
    return 0;
}

void compiler_preprocessor_init(CompilerPreprocessor *preprocessor) {
    preprocessor->include_dir_count = preprocessor->macro_count = 0;
    /* Include the builtins recognized by could_be_builtin_macro. */
    preprocessor->macro_initials = initial_bit('W') | initial_bit('S') | initial_bit('F') | initial_bit('_');
    rt_memset(preprocessor->macro_index, 0, sizeof(preprocessor->macro_index));
    preprocessor->error_path[0] = preprocessor->error_message[0] = '\0';
    preprocessor->error_line = 0;
}

int compiler_preprocessor_add_include_dir(CompilerPreprocessor *preprocessor, const char *path) {
    if (preprocessor->include_dir_count >= COMPILER_MAX_INCLUDE_DIRS) {
        return -1;
    }

    rt_copy_string(
        preprocessor->include_dirs[preprocessor->include_dir_count],
        sizeof(preprocessor->include_dirs[preprocessor->include_dir_count]),
        path
    );
    preprocessor->include_dir_count += 1U;
    return 0;
}

static int define_macro(CompilerPreprocessor *preprocessor,
                        const char *name,
                        char parameter_names[][COMPILER_MACRO_NAME_CAPACITY],
                        size_t parameter_count,
                        const char *value) {
    size_t bucket = macro_bucket(preprocessor, name, text_length(name));
    int index = (int)preprocessor->macro_index[bucket] - 1;
    CompilerMacro *macro;
    size_t parameter_index;

    if (index < 0) {
        if (preprocessor->macro_count >= COMPILER_MAX_MACROS) {
            return -1;
        }
        index = (int)preprocessor->macro_count;
        preprocessor->macro_count += 1U;
        preprocessor->macro_index[bucket] = (unsigned int)index + 1U;
        /* #undef need not clear bits; false positives just use the normal lookup. */
        preprocessor->macro_initials |= initial_bit(name[0]);
    }

    macro = &preprocessor->macros[index];
    rt_copy_string(macro->name, sizeof(macro->name), name);
    rt_copy_string(macro->value, sizeof(macro->value), value != 0 ? value : "");
    macro->parameter_count = parameter_count;
    for (parameter_index = 0U; parameter_index < parameter_count; ++parameter_index) {
        rt_copy_string(macro->parameter_names[parameter_index], sizeof(macro->parameter_names[parameter_index]),
                       parameter_names[parameter_index]);
    }
    macro->defined = 1;
    macro->is_function_like = parameter_names != 0;
    return 0;
}

int compiler_preprocessor_define(CompilerPreprocessor *preprocessor, const char *name, const char *value) {
    return define_macro(preprocessor, name, 0, 0U, value);
}

int compiler_preprocessor_undefine(CompilerPreprocessor *preprocessor, const char *name) {
    int index = find_macro(preprocessor, name);

    if (index < 0) {
        return 0;
    }

    preprocessor->macros[index].defined = 0;
    preprocessor->macros[index].is_function_like = 0;
    preprocessor->macros[index].name[0] = '\0';
    preprocessor->macros[index].value[0] = '\0';
    preprocessor->macros[index].parameter_count = 0U;
    return 0;
}

static int preprocessor_expr_parse_or(PreprocessorExprParser *parser, int *value_out);

static void preprocessor_expr_skip_spaces(PreprocessorExprParser *parser) {
    parser->cursor = skip_spaces(parser->cursor);
}

static int preprocessor_expr_match(PreprocessorExprParser *parser, const char *token) {
    size_t index = 0U;

    preprocessor_expr_skip_spaces(parser);
    while (token[index] != '\0') {
        if (parser->cursor[index] != token[index]) return 0;
        index += 1U;
    }
    parser->cursor += index;
    return 1;
}

static int preprocessor_expr_read_identifier(PreprocessorExprParser *parser, char *name, size_t name_size) {
    size_t length = 0U;

    preprocessor_expr_skip_spaces(parser);
    if (!is_identifier_start(*parser->cursor)) return -1;
    while (is_identifier_continue(*parser->cursor) && length + 1U < name_size) {
        name[length++] = *parser->cursor++;
    }
    name[length] = '\0';
    while (is_identifier_continue(*parser->cursor)) parser->cursor += 1;
    return 0;
}

static int preprocessor_expr_macro_value(PreprocessorExprParser *parser, int macro_index, int *value_out) {
    PreprocessorExprParser nested;
    const char *value;

    if (macro_index < 0 || !parser->preprocessor->macros[macro_index].defined) {
        *value_out = 0;
        return 0;
    }
    value = parser->preprocessor->macros[macro_index].value;
    if (value[0] == '\0') {
        *value_out = 0;
        return 0;
    }
    if (parser->depth >= 16) {
        *value_out = 1;
        return 0;
    }
    nested.preprocessor = parser->preprocessor;
    nested.cursor = value;
    nested.depth = parser->depth + 1;
    if (preprocessor_expr_parse_or(&nested, value_out) != 0) {
        *value_out = 1;
        return 0;
    }
    preprocessor_expr_skip_spaces(&nested);
    if (*nested.cursor != '\0') *value_out = 1;
    return 0;
}

static int preprocessor_expr_parse_number(PreprocessorExprParser *parser, int *value_out) {
    unsigned long long value = 0ULL;
    int sign = 1;

    preprocessor_expr_skip_spaces(parser);
    if (*parser->cursor == '+') parser->cursor += 1;
    else if (*parser->cursor == '-') {
        sign = -1;
        parser->cursor += 1;
    }
    if (*parser->cursor < '0' || *parser->cursor > '9') return -1;
    while (*parser->cursor >= '0' && *parser->cursor <= '9') {
        value = value * 10ULL + (unsigned long long)(*parser->cursor - '0');
        parser->cursor += 1;
    }
    while (*parser->cursor == 'u' || *parser->cursor == 'U' || *parser->cursor == 'l' || *parser->cursor == 'L') parser->cursor += 1;
    *value_out = sign < 0 ? -(int)value : (int)value;
    return 0;
}

static int preprocessor_expr_parse_primary(PreprocessorExprParser *parser, int *value_out) {
    char name[COMPILER_MACRO_NAME_CAPACITY];
    int index;

    preprocessor_expr_skip_spaces(parser);
    if (preprocessor_expr_match(parser, "(")) {
        if (preprocessor_expr_parse_or(parser, value_out) != 0) return -1;
        return preprocessor_expr_match(parser, ")") ? 0 : -1;
    }
    if ((*parser->cursor >= '0' && *parser->cursor <= '9') ||
        ((*parser->cursor == '+' || *parser->cursor == '-') && parser->cursor[1] >= '0' && parser->cursor[1] <= '9')) {
        return preprocessor_expr_parse_number(parser, value_out);
    }
    if (preprocessor_expr_read_identifier(parser, name, sizeof(name)) != 0) return -1;
    if (names_equal(name, "defined")) {
        int has_paren;
        preprocessor_expr_skip_spaces(parser);
        has_paren = preprocessor_expr_match(parser, "(");
        if (preprocessor_expr_read_identifier(parser, name, sizeof(name)) != 0) return -1;
        if (has_paren && !preprocessor_expr_match(parser, ")")) return -1;
        *value_out = names_equal(name, "__has_builtin") || find_macro(parser->preprocessor, name) >= 0;
        return 0;
    }
    if (names_equal(name, "__has_builtin")) {
        if (!preprocessor_expr_match(parser, "(") ||
            preprocessor_expr_read_identifier(parser, name, sizeof(name)) ||
            !preprocessor_expr_match(parser, ")")) return -1;
        *value_out = has_builtin(parser->preprocessor, name);
        return 0;
    }

    index = find_macro(parser->preprocessor, name);
    return preprocessor_expr_macro_value(parser, index, value_out);
}

static int preprocessor_expr_parse_unary(PreprocessorExprParser *parser, int *value_out) {
    if (preprocessor_expr_match(parser, "!")) {
        if (preprocessor_expr_parse_unary(parser, value_out) != 0) return -1;
        *value_out = !*value_out;
        return 0;
    }
    return preprocessor_expr_parse_primary(parser, value_out);
}

static int preprocessor_expr_parse_equality(PreprocessorExprParser *parser, int *value_out) {
    int right;

    if (preprocessor_expr_parse_unary(parser, value_out) != 0) return -1;
    for (;;) {
        if (preprocessor_expr_match(parser, "==")) {
            if (preprocessor_expr_parse_unary(parser, &right) != 0) return -1;
            *value_out = *value_out == right;
        } else if (preprocessor_expr_match(parser, "!=")) {
            if (preprocessor_expr_parse_unary(parser, &right) != 0) return -1;
            *value_out = *value_out != right;
        } else {
            return 0;
        }
    }
}

static int preprocessor_expr_parse_and(PreprocessorExprParser *parser, int *value_out) {
    int right;

    if (preprocessor_expr_parse_equality(parser, value_out) != 0) return -1;
    while (preprocessor_expr_match(parser, "&&")) {
        if (preprocessor_expr_parse_equality(parser, &right) != 0) return -1;
        *value_out = (*value_out && right) ? 1 : 0;
    }
    return 0;
}

static int preprocessor_expr_parse_or(PreprocessorExprParser *parser, int *value_out) {
    int right;

    if (preprocessor_expr_parse_and(parser, value_out) != 0) return -1;
    while (preprocessor_expr_match(parser, "||")) {
        if (preprocessor_expr_parse_and(parser, &right) != 0) return -1;
        *value_out = (*value_out || right) ? 1 : 0;
    }
    return 0;
}

static int evaluate_expr(CompilerPreprocessor *preprocessor, const char *expr, int *value_out) {
    PreprocessorExprParser parser;

    parser.preprocessor = preprocessor;
    parser.cursor = expr;
    parser.depth = 0;
    if (preprocessor_expr_parse_or(&parser, value_out) != 0) return -1;
    preprocessor_expr_skip_spaces(&parser);
    return *parser.cursor == '\0' ? 0 : -1;
}

static int expand_text(
    CompilerPreprocessor *preprocessor,
    const char *input,
    CompilerSource *source_out,
    size_t *offset,
    int depth,
    int *in_block_comment,
    struct CompilerPlainLine *plain
) {
    size_t i = 0;
    size_t pending = 0;
    unsigned long long initials = 0;

    if (depth > 16) {
        return -1;
    }

    while (input[i] != '\0') {
        if (in_block_comment != 0 && *in_block_comment) {
            while (input[i] != '\0' && !(input[i] == '*' && input[i + 1] == '/')) {
                i += 1;
            }
            if (input[i] == '*' && input[i + 1] == '/') {
                *in_block_comment = 0;
                i += 2;
                if (append_char(source_out, offset, ' ') != 0) {
                    return -1;
                }
            }
            pending = i;
            continue;
        }

        if (input[i] == '"' || input[i] == '\'') {
            char quote = input[i++];
            while (input[i] != '\0') {
                if (input[i] == '\\' && input[i + 1] != '\0') {
                    i += 1;
                } else if (input[i] == quote) {
                    i += 1;
                    break;
                }
                i += 1;
            }
            continue;
        }

        if (input[i] == '/' && input[i + 1] == '/') {
            break;
        }

        if (input[i] == '/' && input[i + 1] == '*') {
            if (append_span(source_out, offset, input + pending, i - pending) != 0 ||
                append_char(source_out, offset, ' ') != 0) {
                return -1;
            }
            if (in_block_comment != 0) {
                *in_block_comment = 1;
            }
            i += 2;
            pending = i;
            continue;
        }

        if (is_identifier_start(input[i])) {
            size_t start = i;
            int index;
            unsigned long long bit = initial_bit(input[i]);
            int candidate = (preprocessor->macro_initials & bit) != 0;
            initials |= bit;

            if (candidate && could_be_builtin_macro(input, i)) {
                int builtin_result;
                if (append_span(source_out, offset, input + pending, i - pending) != 0) {
                    return -1;
                }
                builtin_result = try_expand_builtin_macro(preprocessor, input, &i, source_out, offset, depth, in_block_comment);
                pending = i;
                if (builtin_result < 0) {
                    return -1;
                }
                if (builtin_result > 0) {
                    continue;
                }
            }

            do {
                i += 1;
            } while (is_identifier_continue(input[i]) && i - start + 1U < COMPILER_MACRO_NAME_CAPACITY);
            if (!candidate) {
                continue;
            }

            index = find_macro_span(preprocessor, input + start, i - start);
            if (index >= 0) {
                int nested_block_comment = 0;
                /* Rescan an identifier replacement with the following input.
                   An object alias may name a function-like macro. */
                if (!preprocessor->macros[index].is_function_like && *skip_spaces(input + i) == '(') {
                    int alias = index;
                    for (int n = depth; n < COMPILER_MAX_PREPROCESS_DEPTH; ++n) {
                        const char *value = skip_spaces(preprocessor->macros[alias].value);
                        size_t len = 0;
                        while (is_identifier_continue(value[len])) ++len;
                        if (!len || *skip_spaces(value + len)) break;
                        alias = find_macro_span(preprocessor, value, len);
                        if (alias < 0) break;
                        if (preprocessor->macros[alias].is_function_like) {
                            index = alias;
                            break;
                        }
                    }
                }
                if (append_span(source_out, offset, input + pending, start - pending) != 0) {
                    return -1;
                }
                pending = start;
                if (preprocessor->macros[index].is_function_like) {
                    char args[8][COMPILER_MAX_LINE_LENGTH];
                    char expanded[COMPILER_MAX_LINE_LENGTH];
                    size_t call_cursor = i;
                    size_t end = 0;
                    size_t arg_count = 0;

                    while (input[call_cursor] == ' ' || input[call_cursor] == '\t') {
                        call_cursor += 1U;
                    }
                    if (input[call_cursor] != '(' ||
                        parse_macro_arguments(input, call_cursor, &end, args, sizeof(args) / sizeof(args[0]), &arg_count) != 0) {
                        continue;
                    }
                    if (preprocessor->macros[index].parameter_count == 0U) {
                        rt_copy_string(expanded, sizeof(expanded), preprocessor->macros[index].value);
                    } else if (arg_count != preprocessor->macros[index].parameter_count ||
                               substitute_macro_parameter(&preprocessor->macros[index], args, arg_count, expanded, sizeof(expanded)) != 0) {
                        continue;
                    }
                    i = end;
                    if (expand_text(preprocessor, expanded, source_out, offset, depth + 1, &nested_block_comment, 0) != 0) {
                        return -1;
                    }
                } else if (expand_text(preprocessor, preprocessor->macros[index].value, source_out, offset, depth + 1, &nested_block_comment, 0) != 0) {
                    return -1;
                }
                pending = i;
            }
            continue;
        }

        i += 1;
    }

    /* Replacements and block comments advance pending; // stops before NUL. */
    if (plain != 0 && pending == 0 && input[i] == '\0') {
        plain->initials = initials;
        plain->length = i + 1U;
    }
    return append_span(source_out, offset, input + pending, i - pending);
}

static int resolve_include_path(
    const CompilerPreprocessor *preprocessor,
    const char *name,
    const char *current_dir,
    int quoted,
    char *resolved_path,
    size_t resolved_size
) {
    size_t i;

    if (quoted && tool_join_path(current_dir, name, resolved_path, resolved_size) == 0 && path_exists(resolved_path)) {
        return 0;
    }

    for (i = 0; i < preprocessor->include_dir_count; ++i) {
        if (tool_join_path(preprocessor->include_dirs[i], name, resolved_path, resolved_size) == 0 && path_exists(resolved_path)) {
            return 0;
        }
    }

    if (!quoted && path_exists(name)) {
        rt_copy_string(resolved_path, resolved_size, name);
        return 0;
    }

    return -1;
}

static int preprocess_file_internal(
    CompilerPreprocessor *preprocessor,
    const char *path,
    CompilerSource *source_out,
    size_t *offset,
    int depth,
    CompilerLineMap *map
);

static int handle_directive(
    CompilerPreprocessor *preprocessor,
    const char *directive_line,
    const char *path,
    const char *current_dir,
    unsigned long long line_no,
    CompilerConditionalFrame *frames,
    size_t *frame_count,
    int *active_out,
    CompilerSource *source_out,
    size_t *offset,
    int depth
) {
    char directive[32];
    char argument[COMPILER_MAX_LINE_LENGTH];
    const char *cursor = skip_spaces(directive_line + 1);
    size_t length = 0;
    size_t arg_length = 0;
    int active = *active_out;

    while (is_identifier_continue(*cursor) && length + 1 < sizeof(directive)) {
        directive[length++] = *cursor++;
    }
    directive[length] = '\0';
    cursor = skip_spaces(cursor);
    rt_copy_string(argument, sizeof(argument), cursor);
    trim_trailing_spaces(argument);

    if (names_equal(directive, "ifdef") || names_equal(directive, "ifndef") || names_equal(directive, "if")) {
        int condition = 0;
        CompilerConditionalFrame frame;

        if (*frame_count >= COMPILER_MAX_CONDITIONAL_DEPTH) {
            set_error(preprocessor, path, line_no, "conditional nesting too deep");
            return -1;
        }

        frame.parent_active = active;
        if (!active) {
            condition = 0;
        } else if (names_equal(directive, "ifdef")) {
            condition = names_equal(argument, "__has_builtin") || find_macro(preprocessor, argument) >= 0;
        } else if (names_equal(directive, "ifndef")) {
            condition = !names_equal(argument, "__has_builtin") && find_macro(preprocessor, argument) < 0;
        } else if (evaluate_expr(preprocessor, argument, &condition) != 0) {
            condition = 0;
        }

        frame.current_active = frame.parent_active && condition;
        frame.branch_taken = frame.current_active;
        frames[*frame_count] = frame;
        *frame_count += 1U;
        *active_out = frame.current_active;
        return append_char(source_out, offset, '\n');
    }

    if (names_equal(directive, "elif")) {
        CompilerConditionalFrame *frame;
        int condition = 0;

        if (*frame_count == 0) {
            set_error(preprocessor, path, line_no, "unexpected #elif");
            return -1;
        }

        frame = &frames[*frame_count - 1];
        if (frame->parent_active && !frame->branch_taken) {
            if (evaluate_expr(preprocessor, argument, &condition) != 0) {
                condition = 0;
            }
        }
        frame->current_active = frame->parent_active && !frame->branch_taken && condition;
        if (frame->current_active) {
            frame->branch_taken = 1;
        }
        *active_out = frame->current_active;
        return append_char(source_out, offset, '\n');
    }

    if (names_equal(directive, "else")) {
        CompilerConditionalFrame *frame;

        if (*frame_count == 0) {
            set_error(preprocessor, path, line_no, "unexpected #else");
            return -1;
        }

        frame = &frames[*frame_count - 1];
        frame->current_active = frame->parent_active && !frame->branch_taken;
        frame->branch_taken = 1;
        *active_out = frame->current_active;
        return append_char(source_out, offset, '\n');
    }

    if (names_equal(directive, "endif")) {
        if (*frame_count == 0) {
            set_error(preprocessor, path, line_no, "unexpected #endif");
            return -1;
        }

        *frame_count -= 1U;
        *active_out = (*frame_count == 0) ? 1 : frames[*frame_count - 1].current_active;
        return append_char(source_out, offset, '\n');
    }

    if (!active) {
        return append_char(source_out, offset, '\n');
    }

    if (names_equal(directive, "define")) {
        char name[COMPILER_MACRO_NAME_CAPACITY];
        const char *arg_cursor = skip_spaces(argument);
        while (is_identifier_continue(*arg_cursor) && arg_length + 1 < sizeof(name)) {
            name[arg_length++] = *arg_cursor++;
        }
        name[arg_length] = '\0';

        if (name[0] == '\0') {
            set_error(preprocessor, path, line_no, "invalid #define");
            return -1;
        }
        if (*arg_cursor == '(') {
            char parameter_names[8][COMPILER_MACRO_NAME_CAPACITY];
            size_t parameter_length = 0;
            size_t parameter_count = 0;
            size_t parameter_index;

            arg_cursor += 1;
            for (parameter_index = 0U; parameter_index < 8U; ++parameter_index) {
                parameter_names[parameter_index][0] = '\0';
            }
            for (;;) {
                arg_cursor = skip_spaces(arg_cursor);
                if (*arg_cursor == ')') {
                    break;
                }
                if (arg_cursor[0] == '.' && arg_cursor[1] == '.' && arg_cursor[2] == '.') {
                    set_error(preprocessor, path, line_no, "variadic function-like macros are unsupported");
                    return -1;
                    arg_cursor += 3;
                } else {
                    if (!is_identifier_start(*arg_cursor)) {
                        set_error(preprocessor, path, line_no, "invalid function-like macro parameters");
                        return -1;
                    }
                    if (parameter_count >= 8U) {
                        set_error(preprocessor, path, line_no, "too many function-like macro parameters");
                        return -1;
                    }
                    parameter_length = 0U;
                    while (is_identifier_continue(*arg_cursor) && parameter_length + 1 < sizeof(parameter_names[parameter_count])) {
                        parameter_names[parameter_count][parameter_length++] = *arg_cursor++;
                    }
                    parameter_names[parameter_count][parameter_length] = '\0';
                    parameter_count += 1U;
                }
                arg_cursor = skip_spaces(arg_cursor);
                if (*arg_cursor == ',') {
                    arg_cursor += 1;
                    continue;
                }
                if (*arg_cursor == ')') {
                    break;
                }
                set_error(preprocessor, path, line_no, "invalid function-like macro parameters");
                return -1;
            }
            arg_cursor = skip_spaces(arg_cursor + 1);
            if (define_macro(preprocessor, name, parameter_names, parameter_count, arg_cursor) != 0) {
                set_error(preprocessor, path, line_no, "too many macros");
                return -1;
            }
            return append_char(source_out, offset, '\n');
        }
        arg_cursor = skip_spaces(arg_cursor);
        if (compiler_preprocessor_define(preprocessor, name, arg_cursor) != 0) {
            set_error(preprocessor, path, line_no, "too many macros");
            return -1;
        }
        return append_char(source_out, offset, '\n');
    }

    if (names_equal(directive, "undef")) {
        (void)compiler_preprocessor_undefine(preprocessor, argument);
        return append_char(source_out, offset, '\n');
    }

    if (names_equal(directive, "include")) {
        char include_name[COMPILER_PATH_CAPACITY];
        char resolved_path[COMPILER_PATH_CAPACITY];
        const char *arg_cursor = skip_spaces(argument);
        char terminator = '\0';

        if (*arg_cursor == '"' || *arg_cursor == '<') {
            terminator = (*arg_cursor == '"') ? '"' : '>';
            arg_cursor += 1;
            while (*arg_cursor != '\0' && *arg_cursor != terminator && arg_length + 1 < sizeof(include_name)) {
                include_name[arg_length++] = *arg_cursor++;
            }
            include_name[arg_length] = '\0';
        }

        if (include_name[0] == '\0') {
            set_error(preprocessor, path, line_no, "invalid #include");
            return -1;
        }

        if (resolve_include_path(preprocessor, include_name, current_dir, terminator == '"', resolved_path, sizeof(resolved_path)) == 0) {
            if (preprocess_file_internal(preprocessor, resolved_path, source_out, offset, depth + 1, 0) != 0) {
                return -1;
            }
        } else if (terminator == '"') {
            set_error(preprocessor, path, line_no, "cannot resolve local include");
            return -1;
        } else {
            if (append_char(source_out, offset, '\n') != 0) {
                return -1;
            }
        }
        return 0;
    }

    return append_char(source_out, offset, '\n');
}

static int preprocess_file_internal(
    CompilerPreprocessor *preprocessor,
    const char *path,
    CompilerSource *source_out,
    size_t *offset,
    int depth,
    CompilerLineMap *map
) {
    CompilerSource *loaded = 0;
    CompilerCachedSource *cached;
    const char *data;
    size_t size;
    size_t line_index = 0;
    size_t plain_count = 0;
    CompilerConditionalFrame frames[COMPILER_MAX_CONDITIONAL_DEPTH];
    char current_dir[COMPILER_PATH_CAPACITY];
    unsigned long long line_no = 1;
    size_t frame_count = 0;
    int active = 1;
    int in_block_comment = 0;
    size_t pos = 0;
    int load_result;
    int result = 0;

    if (depth > COMPILER_MAX_PREPROCESS_DEPTH) {
        set_error(preprocessor, path, line_no, "include nesting too deep");
        return -1;
    }

    cached = compiler_source_cache_lookup(path);
    if (cached != 0) {
        data = cached->data;
        size = cached->size;
    } else {
        loaded = (CompilerSource *)rt_malloc(sizeof(*loaded));
        if (loaded == 0) {
            set_error(preprocessor, path, line_no, "out of memory");
            return -1;
        }
        load_result = compiler_load_source(path, loaded);
        if (load_result != 0) {
            set_error(preprocessor, path, line_no, load_result == -2 ? "source file too large" : "cannot read source file");
            rt_free(loaded);
            return -1;
        }
        data = loaded->data;
        size = loaded->size;
        cached = compiler_source_cache_lookup(path);
    }
    if (cached != 0 && depth > 0) {
        /* Bound optional metadata to half the header size, even for tiny lines. */
        plain_count = size / (2U * sizeof(struct CompilerPlainLine));
        if (plain_count != 0 && cached->plain_lines == 0) {
            size_t bytes = plain_count * sizeof(struct CompilerPlainLine);
            cached->plain_lines = (struct CompilerPlainLine *)rt_malloc(bytes);
            if (cached->plain_lines != 0) {
                rt_memset(cached->plain_lines, 0, bytes);
            } else {
                plain_count = 0;
            }
        }
    }

    get_directory_name(path, current_dir, sizeof(current_dir));

    while (pos < size) {
        char line[COMPILER_MAX_LINE_LENGTH];
        const char *trimmed;
        size_t start = pos;
        struct CompilerPlainLine *plain = line_index < plain_count ? &cached->plain_lines[line_index] : 0;
        size_t line_length = 0;
        unsigned long long consumed_lines = 0;
        int continued;

        line_index += 1U;
        /* Only raw bytes can be reused. Directives always run in this TU's state. */
        if (plain != 0 && plain->length != 0 &&
            (!active || (!in_block_comment && !(plain->initials & preprocessor->macro_initials)))) {
            if (append_span(source_out, offset, active ? data + pos : "\n", active ? plain->length : 1U) != 0) {
                set_error(preprocessor, path, line_no, "preprocessed output exceeds stage0 capacity");
                result = -1;
                break;
            }
            pos += plain->length;
            if (map) map->lines[map->count++] = (unsigned int)line_no;
            line_no += 1U;
            continue;
        }

        do {
            size_t room = sizeof(line) - line_length - 1U;
            size_t limit = size - pos < room ? size - pos : room;
            size_t chunk = rt_find_byte(data + pos, limit, '\n');
            memcpy(line + line_length, data + pos, chunk);
            line_length += chunk;
            pos += chunk;
            continued = 0;
            if (pos < size && data[pos] == '\n') {
                pos += 1;
                consumed_lines += 1ULL;
            }
            if (line_length > 0 && line[line_length - 1] == '\\') {
                line_length -= 1U;
                continued = 1;
            }
        } while (continued && pos < size);
        line[line_length] = '\0';

        if (consumed_lines == 0ULL) {
            consumed_lines = 1ULL;
        }

        trimmed = skip_spaces(line);
        if (trimmed[0] == '#') {
            size_t before = *offset;
            if (handle_directive(preprocessor, trimmed, path, current_dir, line_no, frames, &frame_count, &active, source_out, offset, depth) != 0) {
                result = -1;
                break;
            }
            if (map) {
                for (size_t i = before; i < *offset; ++i) {
                    if (source_out->data[i] == '\n') map->lines[map->count++] = (unsigned int)line_no;
                }
            }
        } else if (active) {
            struct CompilerPlainLine summary;
            summary.length = 0;
            if (expand_text(preprocessor, line, source_out, offset, 0, &in_block_comment, &summary) != 0 ||
                append_char(source_out, offset, '\n') != 0) {
                set_error(preprocessor, path, line_no, "preprocessed output exceeds stage0 capacity");
                result = -1;
                break;
            }
            /* Exclude splices, embedded NULs, split lines and an unterminated EOF. */
            if (plain != 0 && summary.length == pos - start && data[pos - 1U] == '\n') {
                *plain = summary;
            }
        } else if (append_char(source_out, offset, '\n') != 0) {
            set_error(preprocessor, path, line_no, "preprocessed output exceeds stage0 capacity");
            result = -1;
            break;
        }

        if (map && trimmed[0] != '#') map->lines[map->count++] = (unsigned int)line_no;
        line_no += consumed_lines;
    }

    if (map) map->lines[map->count++] = (unsigned int)line_no;
    if (loaded != 0) {
        rt_free(loaded);
    }
    return result;
}

int compiler_preprocess_file(CompilerPreprocessor *preprocessor, const char *path, CompilerSource *source_out) {
    return compiler_preprocess_file_mapped(preprocessor, path, source_out, 0);
}

int compiler_preprocess_file_mapped(CompilerPreprocessor *preprocessor, const char *path,
                                    CompilerSource *source_out, CompilerLineMap *map) {
    size_t offset = 0;

    if (map) map->count = 0;
    source_out->size = 0;
    source_out->data[0] = '\0';
    rt_copy_string(source_out->path, sizeof(source_out->path), path);

    if (preprocess_file_internal(preprocessor, path, source_out, &offset, 0, map) != 0) {
        return -1;
    }

    source_out->size = offset;
    source_out->data[offset] = '\0';
    return 0;
}

const char *compiler_preprocessor_error_message(const CompilerPreprocessor *preprocessor) {
    return preprocessor->error_message;
}

const char *compiler_preprocessor_error_path(const CompilerPreprocessor *preprocessor) {
    return preprocessor->error_path;
}

unsigned long long compiler_preprocessor_error_line(const CompilerPreprocessor *preprocessor) {
    return preprocessor->error_line;
}

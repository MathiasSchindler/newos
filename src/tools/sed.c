#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define SED_PATTERN_CAPACITY 256
#define SED_LINE_CAPACITY 8192
#define SED_MAX_COMMANDS 64

typedef enum {
    SED_COMMAND_SUBSTITUTE,
    SED_COMMAND_DELETE,
    SED_COMMAND_PRINT,
    SED_COMMAND_QUIT,
    SED_COMMAND_APPEND,
    SED_COMMAND_INSERT,
    SED_COMMAND_CHANGE
} SedCommandKind;

typedef enum {
    SED_ADDRESS_NONE,
    SED_ADDRESS_LINE,
    SED_ADDRESS_PATTERN
} SedAddressType;

typedef struct {
    ToolRegexPattern prepared;
    ToolByteBuffer normalized;
} SedRegex;

typedef struct {
    SedAddressType type;
    unsigned long long line_number;
    char pattern[SED_PATTERN_CAPACITY];
    SedRegex regex;
} SedAddress;

typedef struct {
    SedAddress start;
    SedAddress end;
    SedCommandKind kind;
    char old_text[SED_PATTERN_CAPACITY];
    char new_text[SED_PATTERN_CAPACITY];
    char extra_text[SED_PATTERN_CAPACITY];
    SedRegex regex;
    int global;
    int range_active;
} SedCommand;

typedef struct {
    SedCommand commands[SED_MAX_COMMANDS];
    size_t count;
    int suppress_default_output;
    int extended_regex;
    char record_delimiter;
} SedProgram;

typedef struct {
    int deleted;
    int quit;
    unsigned int explicit_prints;
    const char *text;
    size_t length;
    unsigned int before_count;
    unsigned int after_count;
    const char *before_texts[SED_MAX_COMMANDS];
    const char *after_texts[SED_MAX_COMMANDS];
} SedExecutionResult;

static void print_usage(const char *program_name) {
    tool_write_usage(program_name, "[-Enrz] [-i[SUFFIX]] [-f script] [expression] [file ...]");
}

static int parse_delimited(const char *expr, size_t *pos, char delimiter, char *out) {
    size_t n = 0;
    while (expr[*pos] && expr[*pos] != delimiter) {
        if (n == SED_PATTERN_CAPACITY - 1U) return -1;
        out[n++] = expr[(*pos)++];
    }
    if (!expr[*pos]) return -1;
    out[n] = '\0';
    ++*pos;
    return 0;
}

static int parse_address(const char *expr, size_t *pos, SedAddress *address) {
    if (expr[*pos] >= '0' && expr[*pos] <= '9') {
        unsigned long long value = 0;

        while (expr[*pos] >= '0' && expr[*pos] <= '9') {
            value = value * 10ULL + (unsigned long long)(expr[*pos] - '0');
            *pos += 1;
        }

        address->type = SED_ADDRESS_LINE;
        address->line_number = value;
        return 1;
    }

    if (expr[*pos] == '/') {
        *pos += 1;
        if (parse_delimited(expr, pos, '/', address->pattern)) return -1;
        address->type = SED_ADDRESS_PATTERN;
        return 1;
    }

    return 0;
}

static int parse_command_expression(const char *expr, SedCommand *command) {
    size_t pos = 0;
    int address_result;

    rt_memset(command, 0, sizeof(*command));

    address_result = parse_address(expr, &pos, &command->start);
    if (address_result < 0) {
        return -1;
    }

    if (expr[pos] == ',') {
        pos += 1;
        if (parse_address(expr, &pos, &command->end) <= 0) {
            return -1;
        }
    }

    if (expr[pos] == 's' && expr[pos + 1] != '\0') {
        char delimiter = expr[pos + 1];
        command->kind = SED_COMMAND_SUBSTITUTE;
        pos += 2;
        if (parse_delimited(expr, &pos, delimiter, command->old_text) ||
            parse_delimited(expr, &pos, delimiter, command->new_text)) return -1;

        if (expr[pos] == 'g') {
            command->global = 1;
            pos += 1;
        }
    } else if (expr[pos] == 'd' && expr[pos + 1] == '\0') {
        command->kind = SED_COMMAND_DELETE;
        pos += 1;
    } else if (expr[pos] == 'p' && expr[pos + 1] == '\0') {
        command->kind = SED_COMMAND_PRINT;
        pos += 1;
    } else if (expr[pos] == 'q' && expr[pos + 1] == '\0') {
        command->kind = SED_COMMAND_QUIT;
        pos += 1;
    } else if (expr[pos] == 'a' || expr[pos] == 'i' || expr[pos] == 'c') {
        char op = expr[pos];

        if (op == 'a') {
            command->kind = SED_COMMAND_APPEND;
        } else if (op == 'i') {
            command->kind = SED_COMMAND_INSERT;
        } else {
            command->kind = SED_COMMAND_CHANGE;
        }

        pos += 1;
        while (expr[pos] == ' ' || expr[pos] == '\t') {
            pos += 1;
        }
        if (expr[pos] == '\\') {
            pos += 1;
        }
        while (expr[pos] == ' ' || expr[pos] == '\t') {
            pos += 1;
        }
        rt_copy_string(command->extra_text, sizeof(command->extra_text), expr + pos);
        pos = rt_strlen(expr);
    } else {
        return -1;
    }

    while (expr[pos] == ' ' || expr[pos] == '\t') {
        pos += 1;
    }

    return expr[pos] == '\0' ? 0 : -1;
}

static int add_command_expression(char *buffer, SedProgram *program) {
    if (program->count >= SED_MAX_COMMANDS) {
        return -1;
    }

    tool_trim_whitespace(buffer);

    if (buffer[0] == '\0' || buffer[0] == '#') {
        return 0;
    }

    if (parse_command_expression(buffer, &program->commands[program->count]) != 0) {
        return -1;
    }

    program->count += 1;
    return 0;
}

static int load_program_text(const char *text, SedProgram *program) {
    char current[512];
    size_t current_len = 0;
    size_t i;

    for (i = 0;; ++i) {
        char ch = text[i];

        if (ch == ';' || ch == '\n' || ch == '\0') {
            current[current_len] = '\0';
            if (add_command_expression(current, program) != 0) {
                return -1;
            }
            current_len = 0;

            if (ch == '\0') {
                break;
            }
        } else if (current_len + 1 < sizeof(current)) {
            current[current_len++] = ch;
        }
    }

    return 0;
}

static int load_script_file(const char *path, SedProgram *program) {
    int fd;
    int should_close;
    char chunk[1024];
    char line[512];
    size_t line_len = 0;
    long bytes_read;
    int status = 0;

    if (tool_open_input(path, &fd, &should_close) != 0) {
        return -1;
    }

    while ((bytes_read = platform_read(fd, chunk, sizeof(chunk))) > 0) {
        long i;

        for (i = 0; i < bytes_read; ++i) {
            char ch = chunk[i];

            if (ch == '\n') {
                line[line_len] = '\0';
                if (load_program_text(line, program) != 0) {
                    status = -1;
                    goto done;
                }
                line_len = 0;
            } else if (line_len + 1 < sizeof(line)) {
                line[line_len++] = ch;
            }
        }
    }

    if (bytes_read < 0) status = -1;
    else if (line_len > 0) {
        line[line_len] = '\0';
        status = load_program_text(line, program);
    }

done:
    tool_close_input(fd, should_close);
    return status;
}

static int prepare_regex(const SedProgram *program, SedRegex *regex, const char *pattern) {
    if (regex->prepared.pattern) return 0;
    int rc = program->extended_regex ? tool_regex_prepare(&regex->prepared, pattern) :
        tool_regex_prepare_bre(&regex->prepared, pattern, &regex->normalized);
    if (rc) regex->prepared.pattern = 0;
    return rc;
}

static int address_matches(const SedProgram *program, SedAddress *address, unsigned long long line_no, const char *line) {
    if (address->type == SED_ADDRESS_NONE) {
        return 1;
    }
    if (address->type == SED_ADDRESS_LINE) {
        return address->line_number == line_no;
    }
    size_t start, end;
    return !prepare_regex(program, &address->regex, address->pattern) &&
           tool_regex_search_prepared(&address->regex.prepared, line, 0, &start, &end) > 0;
}

static int command_applies(SedProgram *program, SedCommand *command, unsigned long long line_no, const char *line) {
    if (!command->range_active && !address_matches(program, &command->start, line_no, line)) return 0;
    if (command->end.type != SED_ADDRESS_NONE)
        command->range_active = !address_matches(program, &command->end, line_no, line);
    return 1;
}

static void reset_program_state(SedProgram *program) {
    size_t i;

    for (i = 0; i < program->count; ++i) {
        program->commands[i].range_active = 0;
    }
}

static int process_line(SedProgram *program,
                        unsigned long long line_no,
                        char *current,
                        char *scratch,
                        SedExecutionResult *result) {
    size_t i;

    result->deleted = result->quit = 0;
    result->explicit_prints = result->before_count = result->after_count = 0;

    for (i = 0; i < program->count; ++i) {
        SedCommand *command = &program->commands[i];
        if (command_applies(program, command, line_no, current)) {
            if (command->kind == SED_COMMAND_SUBSTITUTE) {
                if (prepare_regex(program, &command->regex, command->old_text) ||
                    tool_regex_replace_prepared(&command->regex.prepared, command->new_text, current,
                                                command->global, scratch, SED_LINE_CAPACITY, 0, &result->length)) {
                    return -1;
                }
                char *swap = current;
                current = scratch;
                scratch = swap;
            } else if (command->kind == SED_COMMAND_DELETE) {
                result->deleted = 1;
                break;
            } else if (command->kind == SED_COMMAND_PRINT) {
                result->explicit_prints += 1U;
            } else if (command->kind == SED_COMMAND_QUIT) {
                result->quit = 1;
                break;
            } else if (command->kind == SED_COMMAND_APPEND) {
                result->after_texts[result->after_count++] = command->extra_text;
            } else {
                result->before_texts[result->before_count++] = command->extra_text;
                if (command->kind == SED_COMMAND_CHANGE) {
                    result->deleted = 1;
                    break;
                }
            }
        }
    }

    result->text = current;
    return 0;
}

static int write_record(ToolOutputBuffer *output, const char *text, char delimiter) {
    return tool_output_buffer_write_cstr(output, text) != 0 ? -1 : tool_output_buffer_write_char(output, delimiter);
}

static int write_result_output(ToolOutputBuffer *output, const SedProgram *program, const SedExecutionResult *result) {
    unsigned int i;

    for (i = 0U; i < result->before_count; ++i) {
        if (write_record(output, result->before_texts[i], program->record_delimiter) != 0) {
            return -1;
        }
    }

    if (!result->deleted) {
        unsigned int copies = result->explicit_prints + !program->suppress_default_output;
        for (i = 0; i < copies; ++i)
            if (tool_output_buffer_write(output, result->text, result->length) ||
                tool_output_buffer_write_char(output, program->record_delimiter)) return -1;
    }

    for (i = 0U; i < result->after_count; ++i) {
        if (write_record(output, result->after_texts[i], program->record_delimiter) != 0) {
            return -1;
        }
    }

    return 0;
}

static int sed_stream_to_fd(int input_fd, int output_fd, SedProgram *program) {
    char line[SED_LINE_CAPACITY];
    char out[SED_LINE_CAPACITY];
    SedExecutionResult result;
    ToolRecordReader reader;
    ToolOutputBuffer output;
    unsigned long long line_no = 1;
    int has_record = 0;
    int read_status;

    reset_program_state(program);
    tool_output_buffer_init(&output, output_fd);
    tool_record_reader_init(&reader, input_fd, program->record_delimiter);

    while ((read_status = tool_record_reader_next(&reader, line, sizeof(line), &has_record)) == 0 && has_record) {
        result.length = reader.record_length;
        if (process_line(program, line_no, line, out, &result) != 0) {
            return -1;
        }
        /* Newline mode historically stops at an embedded NUL. */
        if (program->record_delimiter && result.text == line && !result.deleted)
            result.length = rt_find_byte(line, result.length, 0);
        if (write_result_output(&output, program, &result) != 0) {
            return -1;
        }
        line_no += 1;
        if (result.quit) {
            return tool_output_buffer_flush(&output);
        }
    }

    return read_status == 0 && tool_output_buffer_flush(&output) == 0 ? 0 : -1;
}

static int build_appended_path(const char *path, const char *suffix, char *buffer, size_t buffer_size) {
    size_t path_len = rt_strlen(path);
    size_t suffix_len = rt_strlen(suffix);

    if (path_len + suffix_len + 1U > buffer_size) {
        return -1;
    }

    memcpy(buffer, path, path_len);
    memcpy(buffer + path_len, suffix, suffix_len);
    buffer[path_len + suffix_len] = '\0';
    return 0;
}

static int build_temp_sidecar_path(const char *path, const char *tag, char *buffer, size_t buffer_size) {
    char pid_text[32];

    rt_unsigned_to_string((unsigned long long)platform_get_process_id(), pid_text, sizeof(pid_text));
    if (build_appended_path(path, tag, buffer, buffer_size) != 0) {
        return -1;
    }
    return build_appended_path(buffer, pid_text, buffer, buffer_size);
}

static int sed_rewrite_in_place(const char *path, SedProgram *program, const char *backup_suffix) {
    PlatformDirEntry info;
    char input_copy[1024];
    char output_copy[1024];
    char backup_path[1024];
    int input_fd = -1;
    int output_fd = -1;
    int status = -1;

    if (platform_get_path_info(path, &info) != 0) {
        return -1;
    }
    if (build_temp_sidecar_path(path, ".sedin.", input_copy, sizeof(input_copy)) != 0 ||
        build_temp_sidecar_path(path, ".sedout.", output_copy, sizeof(output_copy)) != 0) {
        return -1;
    }

    if (tool_copy_file(path, input_copy) != 0) {
        return -1;
    }

    if (backup_suffix != 0 && backup_suffix[0] != '\0') {
        if (build_appended_path(path, backup_suffix, backup_path, sizeof(backup_path)) != 0 ||
            tool_copy_file(path, backup_path) != 0) {
            (void)platform_remove_file(input_copy);
            return -1;
        }
    }

    input_fd = platform_open_read(input_copy);
    output_fd = platform_open_write(output_copy, info.mode & 0777U);
    if (input_fd < 0 || output_fd < 0) {
        goto cleanup;
    }

    if (sed_stream_to_fd(input_fd, output_fd, program) != 0) {
        goto cleanup;
    }

    platform_close(input_fd);
    platform_close(output_fd);
    input_fd = -1;
    output_fd = -1;

    if (platform_rename_path(output_copy, path) != 0) {
        goto cleanup;
    }

    status = 0;

cleanup:
    if (input_fd >= 0) {
        platform_close(input_fd);
    }
    if (output_fd >= 0) {
        platform_close(output_fd);
    }
    (void)platform_remove_file(input_copy);
    if (status != 0) {
        (void)platform_remove_file(output_copy);
    }
    return status;
}

int main(int argc, char **argv) {
    SedProgram program;
    ToolOptState s;
    int r;
    int i;
    int exit_code = 0;
    int in_place = 0;
    const char *backup_suffix = 0;

    program.count = 0;
    program.suppress_default_output = program.extended_regex = 0;
    program.record_delimiter = '\n';

    tool_opt_init(&s, argc, argv, tool_base_name(argv[0]),
                  "[-Enrz] [-i[SUFFIX]] [-f script] [expression] [file ...]");
    while ((r = tool_opt_next(&s)) == TOOL_OPT_FLAG) {
        if (rt_strcmp(s.flag, "-n") == 0) {
            program.suppress_default_output = 1;
        } else if (rt_strcmp(s.flag, "-E") == 0 || rt_strcmp(s.flag, "-r") == 0 || rt_strcmp(s.flag, "--regexp-extended") == 0) {
            program.extended_regex = 1;
        } else if (rt_strcmp(s.flag, "-z") == 0 || rt_strcmp(s.flag, "--null-data") == 0) {
            program.record_delimiter = '\0';
        } else if (rt_strcmp(s.flag, "-i") == 0) {
            in_place = 1;
            backup_suffix = "";
        } else if (s.flag[1] == 'i') {
            /* -iSUFFIX: inline edit with backup suffix embedded in flag */
            in_place = 1;
            backup_suffix = s.flag + 2;
        } else if (rt_strcmp(s.flag, "-f") == 0) {
            if (tool_opt_require_value(&s) != 0) return 1;
            if (load_script_file(s.value, &program) != 0) {
                rt_write_cstr(2, "sed: cannot load script ");
                rt_write_line(2, s.value);
                return 1;
            }
        } else if (rt_strcmp(s.flag, "-e") == 0) {
            if (tool_opt_require_value(&s) != 0) return 1;
            if (load_program_text(s.value, &program) != 0) {
                print_usage(argv[0]);
                return 1;
            }
        } else {
            /* Unknown flag: stop option scanning (may be implicit script) */
            s.argi -= 1;
            break;
        }
    }
    if (r == TOOL_OPT_HELP) {
        print_usage(argv[0]);
        return 0;
    }

    if (program.count == 0) {
        if (s.argi >= argc || load_program_text(argv[s.argi], &program) != 0) {
            print_usage(argv[0]);
            return 1;
        }
        s.argi += 1;
    }

    if (in_place && s.argi == argc) {
        print_usage(argv[0]);
        return 1;
    }

    if (s.argi == argc) {
        exit_code = sed_stream_to_fd(0, 1, &program) == 0 ? 0 : 1;
    }

    for (i = s.argi; i < argc; ++i) {
        int fd;
        int should_close;

        if (in_place) {
            if (rt_strcmp(argv[i], "-") == 0) {
                rt_write_line(2, "sed: -i requires file paths");
                exit_code = 1;
                continue;
            }
            if (sed_rewrite_in_place(argv[i], &program, backup_suffix) != 0) {
                rt_write_cstr(2, "sed: cannot edit ");
                rt_write_line(2, argv[i]);
                exit_code = 1;
            }
            continue;
        }

        if (tool_open_input(argv[i], &fd, &should_close) != 0) {
            rt_write_cstr(2, "sed: cannot open ");
            rt_write_line(2, argv[i]);
            exit_code = 1;
            continue;
        }

        if (sed_stream_to_fd(fd, 1, &program) != 0) {
            rt_write_cstr(2, "sed: read error on ");
            rt_write_line(2, argv[i]);
            exit_code = 1;
        }

        tool_close_input(fd, should_close);
    }

    for (size_t j = 0; j < program.count; ++j) {
        SedCommand *command = &program.commands[j];
        tool_byte_buffer_free(&command->start.regex.normalized);
        tool_byte_buffer_free(&command->end.regex.normalized);
        tool_byte_buffer_free(&command->regex.normalized);
    }
    return exit_code;
}

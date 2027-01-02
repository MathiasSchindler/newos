#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define LS_PATH_CAPACITY 1024
#define LS_MODE_TYPE_MASK 0170000U
#define LS_MODE_FIFO 0010000U
#define LS_MODE_DIRECTORY 0040000U
#define LS_MODE_SYMLINK 0120000U
#define LS_MODE_SOCKET 0140000U

typedef enum {
    LS_SORT_NAME,
    LS_SORT_TIME,
    LS_SORT_SIZE
} LsSortMode;

typedef enum {
    LS_TIME_STYLE_HUMAN,
    LS_TIME_STYLE_FULL,
    LS_TIME_STYLE_UNIX
} LsTimeStyle;

typedef struct {
    int show_all;
    int almost_all;
    int directory_as_file;
    int human_readable;
    int long_format;
    int recursive;
    int reverse_order;
    int classify;
    int mark_directories;
    int single_column;
    int show_inode;
    int show_blocks;
    int color_mode;
    int numeric_ids;
    int omit_group;
    int quote_nonprintable;
    LsSortMode sort_mode;
    LsTimeStyle time_style;
} LsOptions;

typedef struct {
    size_t inode_width;
    size_t block_width;
    size_t link_width;
    size_t owner_width;
    size_t group_width;
    size_t size_width;
} LsLayout;

static void print_usage(const char *program_name) {
    tool_write_usage(program_name, "[-aA] [-d] [-h] [-i] [-l] [-R] [-s] [-t] [-S] [-r] [-1] [-F] [-p] [-n] [-G] [-q] [--full-time] [--time-style=STYLE] [--color[=WHEN]] [path ...]");
}

static int compare_entry_names(const void *a, const void *b) {
    const PlatformDirEntry *left = a, *right = b;
    return rt_strcmp(left->name, right->name);
}

static int compare_entry_times(const void *a, const void *b) {
    const PlatformDirEntry *left = a, *right = b;
    if (left->mtime != right->mtime) return left->mtime > right->mtime ? -1 : 1;
    return compare_entry_names(a, b);
}

static int compare_entry_sizes(const void *a, const void *b) {
    const PlatformDirEntry *left = a, *right = b;
    if (left->size != right->size) return left->size > right->size ? -1 : 1;
    return compare_entry_names(a, b);
}

static void sort_entries(PlatformDirEntry *entries, size_t count, const LsOptions *options) {
    rt_sort(entries, count, sizeof(*entries),
            options->sort_mode == LS_SORT_TIME ? compare_entry_times :
            options->sort_mode == LS_SORT_SIZE ? compare_entry_sizes : compare_entry_names);
    if (options->reverse_order) {
        for (size_t i = 0; i < count / 2; ++i) {
            PlatformDirEntry tmp = entries[i];
            entries[i] = entries[count - 1 - i];
            entries[count - 1 - i] = tmp;
        }
    }
}

static int is_dot_or_dotdot(const char *name) {
    return rt_strcmp(name, ".") == 0 || rt_strcmp(name, "..") == 0;
}

static void format_identity(unsigned int value, const char *text, int numeric, char *buffer, size_t buffer_size) {
    if (numeric) {
        rt_unsigned_to_string((unsigned long long)value, buffer, buffer_size);
        return;
    }
    rt_copy_string(buffer, buffer_size, (text != 0 && text[0] != '\0') ? text : "?");
}

static void format_entry_time(long long epoch_seconds, const LsOptions *options, char *buffer, size_t buffer_size) {
    const char *format = "%Y-%m-%d %H:%M";

    if (options->time_style == LS_TIME_STYLE_UNIX) {
        if (epoch_seconds < 0) {
            rt_copy_string(buffer, buffer_size, "0");
        } else {
            rt_unsigned_to_string((unsigned long long)epoch_seconds, buffer, buffer_size);
        }
        return;
    }

    if (options->time_style == LS_TIME_STYLE_FULL) {
        format = "%Y-%m-%d %H:%M:%S";
    }

    if (platform_format_time(epoch_seconds, 1, format, buffer, buffer_size) != 0) {
        if (epoch_seconds < 0) {
            rt_copy_string(buffer, buffer_size, "0");
        } else {
            rt_unsigned_to_string((unsigned long long)epoch_seconds, buffer, buffer_size);
        }
    }
}

static int write_name_text(ToolOutputBuffer *out, const char *text, int replace_nonprintable) {
    if (!replace_nonprintable) return tool_output_buffer_write_cstr(out, text);
    for (size_t i = 0; text[i]; ++i) {
        unsigned char ch = (unsigned char)text[i];
        if (tool_output_buffer_write_char(out, ch < 32U || ch == 127U ? '?' : (char)ch)) return -1;
    }
    return 0;
}

static unsigned long long ls_entry_blocks(const PlatformDirEntry *entry) {
    return (entry->blocks_512 + 1ULL) / 2ULL;
}

static void build_layout(PlatformDirEntry *entries, size_t count, const LsOptions *options, LsLayout *layout) {
    size_t i;

    layout->inode_width = 0U;
    layout->block_width = 0U;
    layout->link_width = 0U;
    layout->owner_width = 0U;
    layout->group_width = 0U;
    layout->size_width = 0U;

    for (i = 0; i < count; ++i) {
        if (options->show_inode) {
            size_t width = tool_count_decimal_digits(entries[i].inode);
            if (width > layout->inode_width) {
                layout->inode_width = width;
            }
        }
        if (options->show_blocks || options->long_format) {
            size_t width = tool_count_decimal_digits(ls_entry_blocks(&entries[i]));
            if (width > layout->block_width) {
                layout->block_width = width;
            }
        }
        if (options->long_format) {
            char owner_buffer[32];
            char group_buffer[32];
            char size_buffer[32];
            size_t link_width = tool_count_decimal_digits((unsigned long long)entries[i].nlink);

            format_identity(entries[i].uid, entries[i].owner, options->numeric_ids, owner_buffer, sizeof(owner_buffer));
            format_identity(entries[i].gid, entries[i].group, options->numeric_ids, group_buffer, sizeof(group_buffer));
            tool_format_size(entries[i].size, options->human_readable, size_buffer, sizeof(size_buffer));

            if (link_width > layout->link_width) {
                layout->link_width = link_width;
            }
            if (rt_strlen(owner_buffer) > layout->owner_width) {
                layout->owner_width = rt_strlen(owner_buffer);
            }
            if (rt_strlen(group_buffer) > layout->group_width) {
                layout->group_width = rt_strlen(group_buffer);
            }
            if (rt_strlen(size_buffer) > layout->size_width) {
                layout->size_width = rt_strlen(size_buffer);
            }
        }
    }
}

static void filter_entries(PlatformDirEntry *entries, size_t *count_io, const LsOptions *options) {
    size_t input = *count_io;
    size_t output = 0;
    size_t i;

    for (i = 0; i < input; ++i) {
        if (options->almost_all && !options->show_all && is_dot_or_dotdot(entries[i].name)) {
            continue;
        }
        if (output != i) {
            entries[output] = entries[i];
        }
        output += 1U;
    }

    *count_io = output;
}

#define ls_use_color(options) tool_should_use_color_fd(1, (options)->color_mode)

static char classify_suffix(const PlatformDirEntry *entry, const LsOptions *options) {
    unsigned int file_type = entry->mode & LS_MODE_TYPE_MASK;

    if (!options->classify && !options->mark_directories) {
        return '\0';
    }
    if (entry->is_dir || file_type == LS_MODE_DIRECTORY) {
        return '/';
    }
    if (!options->classify) {
        return '\0';
    }
    if (file_type == LS_MODE_SYMLINK) {
        return '@';
    }
    if (file_type == LS_MODE_FIFO) {
        return '|';
    }
    if (file_type == LS_MODE_SOCKET) {
        return '=';
    }
    if ((entry->mode & 0111U) != 0U) {
        return '*';
    }
    return '\0';
}

static int entry_color_style(const PlatformDirEntry *entry) {
    unsigned int file_type = entry->mode & LS_MODE_TYPE_MASK;

    if (entry->is_dir || file_type == LS_MODE_DIRECTORY) {
        return TOOL_STYLE_BOLD_BLUE;
    }
    if (file_type == LS_MODE_SYMLINK) {
        return TOOL_STYLE_BOLD_CYAN;
    }
    if (file_type == LS_MODE_SOCKET) {
        return TOOL_STYLE_BOLD_MAGENTA;
    }
    if (file_type == LS_MODE_FIFO) {
        return TOOL_STYLE_YELLOW;
    }
    if ((entry->mode & 0111U) != 0U) {
        return TOOL_STYLE_BOLD_GREEN;
    }
    return TOOL_STYLE_PLAIN;
}

static int print_field(ToolOutputBuffer *out, const char *text, size_t width, int left) {
    size_t n = rt_strlen(text);
    size_t pad = width > n ? width - n : 0;
    return (!left && tool_format_pad(out, ' ', pad)) || tool_output_buffer_write(out, text, n) ||
           (left && tool_format_pad(out, ' ', pad)) || tool_output_buffer_write_char(out, ' ');
}

static int print_numeric_prefix(ToolOutputBuffer *out, unsigned long long value, size_t width) {
    char digits[32];
    size_t n = rt_unsigned_to_string(value, digits, sizeof(digits));
    return (width > n && tool_format_pad(out, ' ', width - n)) ||
           tool_output_buffer_write(out, digits, n) || tool_output_buffer_write_char(out, ' ');
}

static int print_entry_display_name(ToolOutputBuffer *out, const PlatformDirEntry *entry,
                                    const char *full_path, const LsOptions *options, int color) {
    char target[LS_PATH_CAPACITY];
    char suffix = classify_suffix(entry, options);
    int style = color ? entry_color_style(entry) : TOOL_STYLE_PLAIN;
    if ((style != TOOL_STYLE_PLAIN && tool_output_buffer_write_cstr(out, tool_style_sequence(style))) ||
        write_name_text(out, entry->name, options->quote_nonprintable) ||
        (style != TOOL_STYLE_PLAIN && tool_output_buffer_write_cstr(out, tool_style_sequence(TOOL_STYLE_PLAIN))) ||
        (suffix && tool_output_buffer_write_char(out, suffix))) return -1;
    if (full_path && platform_read_symlink(full_path, target, sizeof(target)) == 0) {
        if (tool_output_buffer_write(out, " -> ", 4) || write_name_text(out, target, options->quote_nonprintable))
            return -1;
    }
    return tool_output_buffer_write_char(out, '\n');
}

static int print_metadata(ToolOutputBuffer *out, const PlatformDirEntry *entry,
                          const LsOptions *options, const LsLayout *layout) {
    char mode_buffer[11];
    char size_buffer[32];
    char time_buffer[32];
    char owner_buffer[32];
    char group_buffer[32];

    platform_format_mode(entry->mode, mode_buffer);
    tool_format_size(entry->size, options->human_readable, size_buffer, sizeof(size_buffer));
    format_identity(entry->uid, entry->owner, options->numeric_ids, owner_buffer, sizeof(owner_buffer));
    format_identity(entry->gid, entry->group, options->numeric_ids, group_buffer, sizeof(group_buffer));
    format_entry_time(entry->mtime, options, time_buffer, sizeof(time_buffer));

    return print_field(out, mode_buffer, 0, 0) ||
           print_numeric_prefix(out, entry->nlink, layout->link_width) ||
           print_field(out, owner_buffer, layout->owner_width, 1) ||
           (!options->omit_group && print_field(out, group_buffer, layout->group_width, 1)) ||
           print_field(out, size_buffer, layout->size_width, 0) ||
           print_field(out, time_buffer, 0, 0);
}

static int print_entries(PlatformDirEntry *entries, size_t count, const LsOptions *options, const char *base_path, int path_is_directory) {
    static ToolOutputBuffer out;
    size_t i;
    LsLayout layout;
    int color = ls_use_color(options);

    tool_output_buffer_init(&out, 1);
    sort_entries(entries, count, options);
    build_layout(entries, count, options, &layout);
    for (i = 0; i < count; ++i) {
        char full_path[LS_PATH_CAPACITY];
        const char *entry_path = 0;

        if (options->long_format && (entries[i].mode & LS_MODE_TYPE_MASK) == LS_MODE_SYMLINK) {
            if (!path_is_directory) entry_path = base_path;
            else if (!tool_join_path(base_path, entries[i].name, full_path, sizeof(full_path))) entry_path = full_path;
        }
        if ((options->show_inode && print_numeric_prefix(&out, entries[i].inode, layout.inode_width)) ||
            (options->show_blocks && print_numeric_prefix(&out, ls_entry_blocks(&entries[i]), layout.block_width)) ||
            (options->long_format && print_metadata(&out, &entries[i], options, &layout)) ||
            print_entry_display_name(&out, &entries[i], entry_path, options, color)) goto failed;
    }
    if (!tool_output_buffer_flush(&out)) return 0;
failed:
    tool_write_error("ls", "write error", 0);
    return 1;
}

static int print_single_path(const char *path, const LsOptions *options) {
    PlatformDirEntry entry;

    if (platform_get_path_info(path, &entry) != 0) {
        rt_write_cstr(2, "ls: cannot access ");
        rt_write_line(2, path);
        return 1;
    }

    return print_entries(&entry, 1, options, path, 0);
}

static int compare_names(const void *a, const void *b) {
    const PlatformLightDirEntry *left = a, *right = b;
    return rt_strcmp(left->name, right->name);
}

static int list_names(const char *path, const LsOptions *options, int print_header) {
    static ToolOutputBuffer out;
    PlatformDirEntry current;
    PlatformLightDirEntry *entries = 0;
    size_t count = 0;
    if (platform_get_path_info(path, &current) ||
        (current.is_dir && tool_read_directory(path, options->show_all || options->almost_all, &entries, &count))) {
        tool_write_error("ls", "cannot access ", path);
        return 1;
    }
    tool_output_buffer_init(&out, 1);
    if (!current.is_dir) {
        if (tool_output_buffer_write_cstr(&out, current.name) || tool_output_buffer_write_char(&out, '\n')) goto failed;
    } else if (print_header && (tool_output_buffer_write_cstr(&out, path) ||
                                tool_output_buffer_write(&out, ":\n", 2))) goto failed;
    if (count > 1) rt_sort(entries, count, sizeof(*entries), compare_names);
    for (size_t i = 0; i < count; ++i) {
        const char *name = entries[options->reverse_order ? count - 1 - i : i].name;
        if (options->almost_all && !options->show_all && is_dot_or_dotdot(name)) continue;
        if (tool_output_buffer_write_cstr(&out, name) || tool_output_buffer_write_char(&out, '\n')) goto failed;
    }
    if (tool_output_buffer_flush(&out)) goto failed;
    rt_free(entries);
    return 0;
failed:
    rt_free(entries);
    tool_write_error("ls", "write error", 0);
    return 1;
}

static int read_metadata(const char *path, const LsOptions *options, PlatformDirEntry **entries,
                         size_t *count, int *is_directory) {
    PlatformDirEntry current;
    if (platform_get_path_info(path, &current)) return -1;
    *is_directory = current.is_dir;
    if (!current.is_dir) {
        *entries = rt_malloc(sizeof(current));
        if (!*entries) return -1;
        **entries = current;
        *count = 1;
        return 0;
    }
    PlatformLightDirEntry *names;
    if (tool_read_directory(path, options->show_all || options->almost_all, &names, count)) return -1;
    *entries = *count ? rt_malloc_array(*count, sizeof(**entries)) : 0;
    if (*count && !*entries) {
        rt_free(names);
        return -1;
    }
    for (size_t i = 0; i < *count; ++i) {
        char child[LS_PATH_CAPACITY];
        PlatformDirEntry *entry = *entries + i;
        if (tool_join_path(path, names[i].name, child, sizeof(child)) || platform_get_path_info(child, entry)) {
            rt_free(*entries);
            rt_free(names);
            return -1;
        }
        rt_copy_string(entry->name, sizeof(entry->name), names[i].name);
        entry->is_hidden = names[i].is_hidden;
    }
    rt_free(names);
    return 0;
}

static int list_path(const char *path, const LsOptions *options, int print_header) {
    PlatformDirEntry *entries;
    size_t count = 0;
    int is_directory = 0;
    int exit_code = 0;

    if (options->directory_as_file) {
        return print_single_path(path, options);
    }

    if (!options->long_format && !options->show_inode && !options->show_blocks &&
        !options->recursive && !options->classify && !options->mark_directories &&
        !options->quote_nonprintable && options->sort_mode == LS_SORT_NAME && !ls_use_color(options)) {
        return list_names(path, options, print_header);
    }

    if (read_metadata(path, options, &entries, &count, &is_directory)) {
        tool_write_error("ls", "cannot access ", path);
        return 1;
    }

    if (!is_directory) {
        int result = print_entries(entries, count, options, path, 0);
        rt_free(entries);
        return result;
    }

    filter_entries(entries, &count, options);

    if (print_header) {
        rt_write_cstr(1, path);
        rt_write_line(1, ":");
    }

    if (options->long_format || options->show_blocks) {
        unsigned long long total_blocks = 0ULL;
        size_t i;
        for (i = 0; i < count; ++i) {
            total_blocks += entries[i].blocks_512;
        }
        rt_write_cstr(1, "total ");
        rt_write_uint(1, (total_blocks + 1ULL) / 2ULL);
        rt_write_char(1, '\n');
    }

    if (print_entries(entries, count, options, path, 1)) {
        rt_free(entries);
        return 1;
    }

    if (options->recursive) {
        size_t i;

        for (i = 0; i < count; ++i) {
            char child_path[LS_PATH_CAPACITY];

            if (!entries[i].is_dir || rt_strcmp(entries[i].name, ".") == 0 || rt_strcmp(entries[i].name, "..") == 0) {
                continue;
            }

            if (tool_join_path(path, entries[i].name, child_path, sizeof(child_path)) != 0) {
                exit_code = 1;
                continue;
            }

            rt_write_char(1, '\n');
            if (list_path(child_path, options, 1) != 0) {
                exit_code = 1;
            }
        }
    }

    rt_free(entries);
    return exit_code;
}

int main(int argc, char **argv) {
    LsOptions options;
    int first_path_index = 1;
    int exit_code = 0;
    int i;
    int path_count;

    rt_memset(&options, 0, sizeof(options));
    options.color_mode = TOOL_COLOR_AUTO;
    options.time_style = LS_TIME_STYLE_HUMAN;

    for (i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        size_t j;

        if (rt_strcmp(arg, "--") == 0) {
            first_path_index = i + 1;
            break;
        }

        if (arg[0] == '-' && arg[1] == '-') {
            if (rt_strcmp(arg, "--help") == 0) {
                print_usage(argv[0]);
                return 0;
            }
            if (rt_strcmp(arg, "--all") == 0) {
                options.show_all = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--almost-all") == 0) {
                options.almost_all = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--directory") == 0) {
                options.directory_as_file = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--human-readable") == 0) {
                options.human_readable = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--inode") == 0) {
                options.show_inode = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--long") == 0) {
                options.long_format = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--recursive") == 0) {
                options.recursive = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--reverse") == 0) {
                options.reverse_order = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--classify") == 0) {
                options.classify = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--indicator-style=slash") == 0) {
                options.mark_directories = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--numeric-uid-gid") == 0) {
                options.numeric_ids = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--no-group") == 0) {
                options.omit_group = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--quote-name") == 0) {
                options.quote_nonprintable = 1;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--full-time") == 0) {
                options.long_format = 1;
                options.time_style = LS_TIME_STYLE_FULL;
                first_path_index = i + 1;
                continue;
            }
            if (rt_strncmp(arg, "--time-style=", 13U) == 0) {
                const char *style = arg + 13;
                if (rt_strcmp(style, "unix") == 0) {
                    options.time_style = LS_TIME_STYLE_UNIX;
                } else if (rt_strcmp(style, "full-iso") == 0) {
                    options.time_style = LS_TIME_STYLE_FULL;
                } else if (rt_strcmp(style, "long-iso") == 0 || rt_strcmp(style, "iso") == 0) {
                    options.time_style = LS_TIME_STYLE_HUMAN;
                } else {
                    print_usage(argv[0]);
                    return 1;
                }
                first_path_index = i + 1;
                continue;
            }
            if (rt_strcmp(arg, "--color") == 0) {
                options.color_mode = TOOL_COLOR_AUTO;
                tool_set_global_color_mode(options.color_mode);
                first_path_index = i + 1;
                continue;
            }
            if (rt_strncmp(arg, "--color=", 8U) == 0) {
                if (tool_parse_color_mode(arg + 8, &options.color_mode) != 0) {
                    print_usage(argv[0]);
                    return 1;
                }
                tool_set_global_color_mode(options.color_mode);
                first_path_index = i + 1;
                continue;
            }
            print_usage(argv[0]);
            return 1;
        }

        if (arg[0] != '-' || arg[1] == '\0') {
            first_path_index = i;
            break;
        }

        for (j = 1; arg[j] != '\0'; ++j) {
            switch (arg[j]) {
                case 'a':
                    options.show_all = 1;
                    break;
                case 'A':
                    options.almost_all = 1;
                    break;
                case 'd':
                    options.directory_as_file = 1;
                    break;
                case 'h':
                    options.human_readable = 1;
                    break;
                case 'i':
                    options.show_inode = 1;
                    break;
                case 'l':
                    options.long_format = 1;
                    break;
                case 'R':
                    options.recursive = 1;
                    break;
                case 's':
                    options.show_blocks = 1;
                    break;
                case 't':
                    options.sort_mode = LS_SORT_TIME;
                    break;
                case 'S':
                    options.sort_mode = LS_SORT_SIZE;
                    break;
                case 'r':
                    options.reverse_order = 1;
                    break;
                case '1':
                    options.single_column = 1;
                    break;
                case 'F':
                    options.classify = 1;
                    break;
                case 'p':
                    options.mark_directories = 1;
                    break;
                case 'n':
                    options.numeric_ids = 1;
                    break;
                case 'G':
                    options.omit_group = 1;
                    break;
                case 'q':
                    options.quote_nonprintable = 1;
                    break;
                default:
                    print_usage(argv[0]);
                    return 1;
            }
        }

        first_path_index = i + 1;
    }

    path_count = argc - first_path_index;
    if (path_count <= 0) {
        return list_path(".", &options, 0);
    }

    for (i = first_path_index; i < argc; ++i) {
        int print_header = (path_count > 1 || options.recursive) && !options.directory_as_file;
        int result = list_path(argv[i], &options, print_header);

        if (result != 0) {
            exit_code = result;
        }
        if (i + 1 < argc) {
            rt_write_char(1, '\n');
        }
    }

    return exit_code;
}

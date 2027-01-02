#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define DU_PATH_CAPACITY 1024
#define DU_USAGE "Usage: du [-abchklms] [-L|-P] [--apparent-size] [-B SIZE] [-d N] [path ...]"

typedef struct {
    unsigned long long device, inode;
} DuLink;

typedef struct {
    int summarize;
    int human_readable;
    int apparent_size;
    int all_entries;
    int grand_total;
    int follow_symlinks;
    int count_links;
    DuLink *links;
    size_t links_used, links_capacity;
    int max_depth_set;
    unsigned long long max_depth;
    unsigned long long block_size;
} DuOptions;

static int parse_block_size_text(const char *text, unsigned long long *size_out) {
    char digits[32];
    size_t index = 0;
    unsigned long long value = 0ULL;
    unsigned long long multiplier = 1ULL;
    char suffix;

    if (text == 0 || text[0] == '\0' || size_out == 0) {
        return -1;
    }

    while (text[index] >= '0' && text[index] <= '9' && index + 1U < sizeof(digits)) {
        digits[index] = text[index];
        index += 1U;
    }
    digits[index] = '\0';
    if (index == 0U || rt_parse_uint(digits, &value) != 0) {
        return -1;
    }

    suffix = text[index];
    if (suffix != '\0') {
        if (text[index + 1U] != '\0' &&
            !((text[index + 1U] == 'B' || text[index + 1U] == 'b') && text[index + 2U] == '\0')) {
            return -1;
        }
        if (suffix == 'K' || suffix == 'k') {
            multiplier = 1024ULL;
        } else if (suffix == 'M' || suffix == 'm') {
            multiplier = 1024ULL * 1024ULL;
        } else if (suffix == 'G' || suffix == 'g') {
            multiplier = 1024ULL * 1024ULL * 1024ULL;
        } else if (suffix == 'T' || suffix == 't') {
            multiplier = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
        } else if (suffix == 'P' || suffix == 'p') {
            multiplier = 1024ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL;
        } else if (suffix != 'B' && suffix != 'b') {
            return -1;
        }
    }

    *size_out = value * multiplier;
    return *size_out == 0ULL ? -1 : 0;
}

static void print_total(unsigned long long total, const char *path, const DuOptions *options) {
    char size_text[32];

    tool_format_block_size(total, options->human_readable, options->block_size, size_text, sizeof(size_text));
    rt_write_cstr(1, size_text);
    rt_write_char(1, '\t');
    rt_write_line(1, path);
}

static int within_depth(const DuOptions *options, unsigned long long depth) {
    if (options->summarize) {
        return depth == 0ULL;
    }

    if (!options->max_depth_set) {
        return 1;
    }

    return depth <= options->max_depth;
}

static DuLink *link_slot(DuLink *links, size_t capacity, unsigned long long device, unsigned long long inode) {
    size_t slot = (size_t)((inode ^ device) * 11400714819323198485ULL) & (capacity - 1);
    while (links[slot].inode && (links[slot].inode != inode || links[slot].device != device))
        slot = (slot + 1) & (capacity - 1);
    return &links[slot];
}

static int seen_link(DuOptions *options, const PlatformDirEntry *entry) {
    if (!entry->inode || options->count_links || (entry->nlink < 2 && !options->follow_symlinks)) return 0;
    if (options->links_used >= options->links_capacity / 2) {
        size_t capacity = options->links_capacity ? options->links_capacity * 2 : 32;
        DuLink *links = rt_malloc_array(capacity, sizeof(*links));
        if (!links) return -1;
        rt_memset(links, 0, capacity * sizeof(*links));
        for (size_t i = 0; i < options->links_capacity; ++i) {
            DuLink old = options->links[i];
            if (old.inode) *link_slot(links, capacity, old.device, old.inode) = old;
        }
        rt_free(options->links);
        options->links = links;
        options->links_capacity = capacity;
    }
    DuLink *slot = link_slot(options->links, options->links_capacity, entry->device, entry->inode);
    if (slot->inode) return 1;
    slot->device = entry->device;
    slot->inode = entry->inode;
    ++options->links_used;
    return 0;
}

static unsigned long long du_path(const char *path, DuOptions *options, unsigned long long depth, int *ok_out) {
    PlatformLightDirEntry entry;
    PlatformDirEntry current;
    char lookup_path[DU_PATH_CAPACITY];
    const char *scan_path = path;
    unsigned long long total = 0ULL;
    int rc;

    *ok_out = 0;
    if (options->follow_symlinks && tool_canonicalize_path(path, 1, 0, lookup_path, sizeof(lookup_path)) == 0) {
        scan_path = lookup_path;
    }

    if ((options->follow_symlinks ? platform_get_path_info_follow(scan_path, &current)
                                  : platform_get_path_info(scan_path, &current)) != 0) {
        return 0ULL;
    }

    total = options->apparent_size ? current.size : current.blocks_512 * 512ULL;
    if (!current.is_dir) {
        int seen = seen_link(options, &current);
        if (seen < 0) {
            tool_write_error("du", "out of memory tracking hard links", 0);
            return 0;
        }
        *ok_out = 1;
        if (seen) return 0;
        if ((depth == 0ULL || options->all_entries) && within_depth(options, depth)) {
            print_total(total, path, options);
        }
        return total;
    }

    ToolDirectory dir;
    if (tool_directory_open(&dir, scan_path)) return 0;
    while ((rc = tool_directory_next(&dir, &entry)) > 0) {
        char child_path[DU_PATH_CAPACITY];
        int child_ok = 0;

        if (tool_join_path(scan_path, entry.name, child_path, sizeof(child_path)) != 0) {
            tool_directory_close(&dir);
            return 0ULL;
        }

        total += du_path(child_path, options, depth + 1ULL, &child_ok);
        if (!child_ok) {
            tool_directory_close(&dir);
            return 0ULL;
        }
    }

    tool_directory_close(&dir);
    if (rc < 0) return 0;
    if (within_depth(options, depth)) {
        print_total(total, path, options);
    }

    *ok_out = 1;
    return total;
}

static int parse_depth_text(const char *text, DuOptions *options) {
    unsigned long long depth;

    if (tool_parse_uint_arg(text, &depth, "du", "max depth") != 0) {
        return -1;
    }

    options->max_depth = depth;
    options->max_depth_set = 1;
    return 0;
}

int main(int argc, char **argv) {
    DuOptions options;
    int exit_code = 0;
    int argi = 1;
    int i;
    unsigned long long grand_total = 0ULL;

    rt_memset(&options, 0, sizeof(options));
    options.block_size = 1ULL;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        const char *arg = argv[argi];
        const char *flag;

        if (rt_strcmp(arg, "--") == 0) {
            argi += 1;
            break;
        }

        if (arg[1] == '-' && arg[2] != '\0') {
            if (rt_strcmp(arg, "--count-links") == 0) {
                options.count_links = 1;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--summarize") == 0) {
                options.summarize = 1;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--all") == 0) {
                options.all_entries = 1;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--total") == 0) {
                options.grand_total = 1;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--human-readable") == 0) {
                options.human_readable = 1;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--bytes") == 0) {
                options.apparent_size = 1;
                options.block_size = 1ULL;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--apparent-size") == 0) {
                options.apparent_size = 1;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--dereference") == 0) {
                options.follow_symlinks = 1;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--no-dereference") == 0) {
                options.follow_symlinks = 0;
                argi += 1;
                continue;
            }
            if (rt_strcmp(arg, "--block-size") == 0 && argi + 1 < argc) {
                if (parse_block_size_text(argv[argi + 1], &options.block_size) != 0) {
                    rt_write_line(2, DU_USAGE);
                    return 1;
                }
                argi += 2;
                continue;
            }
            if (arg[2] == 'b' &&
                arg[3] == 'l' &&
                arg[4] == 'o' &&
                arg[5] == 'c' &&
                arg[6] == 'k' &&
                arg[7] == '-' &&
                arg[8] == 's' &&
                arg[9] == 'i' &&
                arg[10] == 'z' &&
                arg[11] == 'e' &&
                arg[12] == '=') {
                if (parse_block_size_text(arg + 13, &options.block_size) != 0) {
                    rt_write_line(2, DU_USAGE);
                    return 1;
                }
                argi += 1;
                continue;
            }
            if (arg[2] == 'm' &&
                arg[3] == 'a' &&
                arg[4] == 'x' &&
                arg[5] == '-' &&
                arg[6] == 'd' &&
                arg[7] == 'e' &&
                arg[8] == 'p' &&
                arg[9] == 't' &&
                arg[10] == 'h') {
                if (arg[11] == '=') {
                    if (parse_depth_text(arg + 12, &options) != 0) {
                        return 1;
                    }
                    argi += 1;
                    continue;
                }
                if (arg[11] == '\0' && argi + 1 < argc) {
                    if (parse_depth_text(argv[argi + 1], &options) != 0) {
                        return 1;
                    }
                    argi += 2;
                    continue;
                }
            }

            rt_write_line(2, DU_USAGE);
            return 1;
        }

        flag = arg + 1;
        while (*flag != '\0') {
            if (*flag == 's') {
                options.summarize = 1;
                flag += 1;
            } else if (*flag == 'h') {
                options.human_readable = 1;
                flag += 1;
            } else if (*flag == 'a') {
                options.all_entries = 1;
                flag += 1;
            } else if (*flag == 'c') {
                options.grand_total = 1;
                flag += 1;
            } else if (*flag == 'b') {
                options.apparent_size = 1;
                options.block_size = 1ULL;
                flag += 1;
            } else if (*flag == 'k') {
                options.block_size = 1024ULL;
                flag += 1;
            } else if (*flag == 'm') {
                options.block_size = 1024ULL * 1024ULL;
                flag += 1;
            } else if (*flag == 'l') {
                options.count_links = 1;
                flag += 1;
            } else if (*flag == 'L') {
                options.follow_symlinks = 1;
                flag += 1;
            } else if (*flag == 'P') {
                options.follow_symlinks = 0;
                flag += 1;
            } else if (*flag == 'B') {
                if (flag[1] != '\0') {
                    if (parse_block_size_text(flag + 1, &options.block_size) != 0) {
                        return 1;
                    }
                    flag += rt_strlen(flag);
                } else {
                    if (argi + 1 >= argc || parse_block_size_text(argv[argi + 1], &options.block_size) != 0) {
                        rt_write_line(2, DU_USAGE);
                        return 1;
                    }
                    argi += 1;
                    flag += 1;
                }
            } else if (*flag == 'd') {
                if (flag[1] != '\0') {
                    if (parse_depth_text(flag + 1, &options) != 0) {
                        return 1;
                    }
                    flag += rt_strlen(flag);
                } else {
                    if (argi + 1 >= argc || parse_depth_text(argv[argi + 1], &options) != 0) {
                        rt_write_line(2, DU_USAGE);
                        return 1;
                    }
                    argi += 1;
                    flag += 1;
                }
            } else {
                rt_write_line(2, DU_USAGE);
                return 1;
            }
        }

        argi += 1;
    }

    if (argi >= argc) {
        int ok = 0;
        unsigned long long total = du_path(".", &options, 0ULL, &ok);
        rt_free(options.links);
        if (!ok) {
            rt_write_line(2, "du: failed to inspect .");
            return 1;
        }
        if (options.grand_total) {
            print_total(total, "total", &options);
        }
        return 0;
    }

    for (i = argi; i < argc; ++i) {
        int ok = 0;
        unsigned long long total = du_path(argv[i], &options, 0ULL, &ok);
        if (!ok) {
            rt_write_cstr(2, "du: failed to inspect ");
            rt_write_line(2, argv[i]);
            exit_code = 1;
            continue;
        }
        grand_total += total;
    }

    if (options.grand_total && argc - argi > 0) {
        print_total(grand_total, "total", &options);
    }

    rt_free(options.links);
    return exit_code;
}

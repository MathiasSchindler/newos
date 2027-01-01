#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define FIND_PATH_CAPACITY 1024
#define FIND_MAX_START_PATHS 64
#define FIND_MAX_EXEC_ARGS 64
#define FIND_MAX_NODES 256
#define FIND_MAX_EXEC_STORAGE 256

enum {
    FIND_NODE_TRUE = 1,
    FIND_NODE_AND,
    FIND_NODE_OR,
    FIND_NODE_NOT,
    FIND_NODE_NAME,
    FIND_NODE_INAME,
    FIND_NODE_PATH,
    FIND_NODE_TYPE,
    FIND_NODE_MTIME,
    FIND_NODE_NEWER,
    FIND_NODE_SIZE,
    FIND_NODE_EMPTY,
    FIND_NODE_PERM,
    FIND_NODE_USER,
    FIND_NODE_GROUP,
    FIND_NODE_PRINT,
    FIND_NODE_PRINT0,
    FIND_NODE_PRUNE,
    FIND_NODE_EXEC
};

typedef struct {
    int type;
    int left;
    int right;
    const char *text;
    char type_filter;
    int relation;
    unsigned long long value;
    int exec_start;
    int exec_count;
} FindNode;

typedef struct {
    int has_mindepth;
    int mindepth;
    int has_maxdepth;
    int maxdepth;
    int node_count;
    int root_node;
    int has_output_action;
    const char *exec_storage[FIND_MAX_EXEC_STORAGE];
    int exec_storage_count;
    FindNode nodes[FIND_MAX_NODES];
} FindOptions;

typedef struct {
    const FindOptions *options;
    long long now;
    ToolOutputBuffer *output;
    int write_failed;
} FindWalkContext;

typedef struct {
    int argc;
    char **argv;
    int index;
    FindOptions *options;
} FindParser;

typedef struct {
    int allow_action;
    int prune;
    int error;
} FindEvalState;

static void print_usage(void) {
    rt_write_line(
        2,
        "Usage: find [path ...] [expression]\n"
        "  predicates: -name/-iname PATTERN -path PATTERN -type b|c|d|f|l|p|s -mtime N -newer FILE -size N[c|k|M] -perm MODE -user USER -group GROUP -empty\n"
        "  operators: ! -not -a -and -o -or ( ... )\n"
        "  actions: -print -print0 -prune -exec CMD {} ;"
    );
}

static int parse_relation_prefix(const char **text, int *relation_out) {
    *relation_out = 0;

    if (**text == '+') {
        *relation_out = 1;
        *text += 1;
    } else if (**text == '-') {
        *relation_out = -1;
        *text += 1;
    }

    return 0;
}

static int parse_size_filter(const char *text, int *relation_out, unsigned long long *size_out) {
    char digits[32];
    size_t length = 0;
    unsigned long long value = 0;
    unsigned long long scale = 1;

    parse_relation_prefix(&text, relation_out);

    while (text[length] != '\0' && text[length] >= '0' && text[length] <= '9') {
        if (length + 1 >= sizeof(digits)) {
            return -1;
        }
        digits[length] = text[length];
        length += 1;
    }

    if (length == 0) {
        return -1;
    }

    digits[length] = '\0';
    if (rt_parse_uint(digits, &value) != 0) {
        return -1;
    }

    if (text[length] == 'k' || text[length] == 'K') {
        scale = 1024ULL;
        length += 1;
    } else if (text[length] == 'm' || text[length] == 'M') {
        scale = 1024ULL * 1024ULL;
        length += 1;
    } else if (text[length] == 'c') {
        scale = 1ULL;
        length += 1;
    }

    if (text[length] != '\0') {
        return -1;
    }

    *size_out = value * scale;
    return 0;
}

static int parse_mtime_filter(const char *text, int *relation_out, unsigned long long *days_out) {
    parse_relation_prefix(&text, relation_out);
    return rt_parse_uint(text, days_out);
}

static int parse_perm_filter(const char *text, int *relation_out, unsigned long long *mode_out) {
    unsigned long long value = 0ULL;
    size_t i = 0U;

    *relation_out = 0;
    if (text[0] == '-') {
        *relation_out = -1;
        text += 1;
    } else if (text[0] == '/' || text[0] == '+') {
        *relation_out = 1;
        text += 1;
    }
    if (text[0] == '\0') {
        return -1;
    }
    while (text[i] != '\0') {
        if (text[i] < '0' || text[i] > '7') {
            return -1;
        }
        value = (value << 3) | (unsigned long long)(text[i] - '0');
        i += 1U;
    }
    *mode_out = value & 07777ULL;
    return 0;
}

static int matches_numeric_filter(unsigned long long actual, int relation, unsigned long long expected) {
    if (relation < 0) {
        return actual < expected;
    }
    if (relation > 0) {
        return actual > expected;
    }
    return actual == expected;
}

static int matches_type_filter(const PlatformDirEntry *entry, char type_filter) {
    if (type_filter == '\0') {
        return 1;
    }
    if (type_filter == 'f') {
        return (entry->mode & 0170000U) == 0100000U || (!entry->is_dir && (entry->mode & 0170000U) == 0U);
    }
    if (type_filter == 'd') {
        return entry->is_dir;
    }
    if (type_filter == 'l') {
        return (entry->mode & 0170000U) == 0120000U;
    }
    if (type_filter == 'b') {
        return (entry->mode & 0170000U) == 0060000U;
    }
    if (type_filter == 'c') {
        return (entry->mode & 0170000U) == 0020000U;
    }
    if (type_filter == 'p') {
        return (entry->mode & 0170000U) == 0010000U;
    }
    if (type_filter == 's') {
        return (entry->mode & 0170000U) == 0140000U;
    }
    return 0;
}

static int matches_perm_filter(unsigned int mode, int relation, unsigned long long expected) {
    unsigned int actual = mode & 07777U;
    unsigned int mask = (unsigned int)(expected & 07777ULL);

    if (relation < 0) {
        return (actual & mask) == mask;
    }
    if (relation > 0) {
        return mask == 0U ? actual == 0U : (actual & mask) != 0U;
    }
    return actual == mask;
}

static int add_node(FindOptions *options, int type) {
    FindNode *node;
    int index;

    if (options->node_count >= FIND_MAX_NODES) {
        return -1;
    }

    index = options->node_count;
    node = &options->nodes[options->node_count++];
    rt_memset(node, 0, sizeof(*node));
    node->type = type;
    node->left = -1;
    node->right = -1;
    node->exec_start = -1;
    return index;
}

static int is_operator_token(const char *arg) {
    return rt_strcmp(arg, "!") == 0 || rt_strcmp(arg, "-not") == 0 || rt_strcmp(arg, "-a") == 0 ||
           rt_strcmp(arg, "-and") == 0 || rt_strcmp(arg, "-o") == 0 || rt_strcmp(arg, "-or") == 0 ||
           rt_strcmp(arg, "(") == 0 || rt_strcmp(arg, ")") == 0;
}

static int is_primary_token(const char *arg) {
    return is_operator_token(arg) || rt_strcmp(arg, "-name") == 0 || rt_strcmp(arg, "-iname") == 0 ||
           rt_strcmp(arg, "-path") == 0 || rt_strcmp(arg, "-type") == 0 || rt_strcmp(arg, "-mtime") == 0 ||
            rt_strcmp(arg, "-newer") == 0 || rt_strcmp(arg, "-size") == 0 || rt_strcmp(arg, "-perm") == 0 ||
            rt_strcmp(arg, "-user") == 0 || rt_strcmp(arg, "-group") == 0 || rt_strcmp(arg, "-empty") == 0 || rt_strcmp(arg, "-mindepth") == 0 ||
           rt_strcmp(arg, "-maxdepth") == 0 || rt_strcmp(arg, "-print") == 0 || rt_strcmp(arg, "-print0") == 0 ||
           rt_strcmp(arg, "-prune") == 0 || rt_strcmp(arg, "-exec") == 0;
}


static void lowercase_copy(char *buffer, size_t buffer_size, const char *text) {
    size_t i = 0U;

    if (buffer_size == 0U) {
        return;
    }

    while (text[i] != '\0' && i + 1U < buffer_size) {
        buffer[i] = tool_ascii_tolower(text[i]);
        i += 1U;
    }
    buffer[i] = '\0';
}

static int wildcard_match_casefold(const char *pattern, const char *text) {
    char lowered_pattern[FIND_PATH_CAPACITY];
    char lowered_text[FIND_PATH_CAPACITY];

    lowercase_copy(lowered_pattern, sizeof(lowered_pattern), pattern);
    lowercase_copy(lowered_text, sizeof(lowered_text), text);
    return tool_wildcard_match(lowered_pattern, lowered_text);
}

static int matches_empty_filter(const char *path, const PlatformDirEntry *entry) {
    if (entry->is_dir) {
        PlatformLightDirEntry entries[2];
        size_t count = 0U;
        int is_directory = 0;
        size_t i;

        /* More than "." and ".." is enough to disprove emptiness. */
        if (platform_collect_light_entries(path, 1, entries, 2, &count, &is_directory) != 0 || !is_directory) {
            return 0;
        }

        for (i = 0U; i < count; ++i) {
            if (rt_strcmp(entries[i].name, ".") != 0 && rt_strcmp(entries[i].name, "..") != 0) {
                return 0;
            }
        }
        return 1;
    }

    return entry->size == 0ULL;
}

static int run_exec_action(const char *path, const FindOptions *options, const FindNode *node) {
    char *spawn_argv[FIND_MAX_EXEC_ARGS + 1];
    int pid;
    int status;
    int i;

    if (node->exec_count <= 0) {
        return 0;
    }

    for (i = 0; i < node->exec_count; ++i) {
        const char *value = options->exec_storage[node->exec_start + i];
        spawn_argv[i] = (char *)(rt_strcmp(value, "{}") == 0 ? path : value);
    }
    spawn_argv[node->exec_count] = 0;

    if (platform_spawn_process(spawn_argv, -1, -1, 0, 0, 0, &pid) != 0) {
        tool_write_error("find", "failed to execute ", spawn_argv[0]);
        return -1;
    }
    if (platform_wait_process(pid, &status) != 0) {
        tool_write_error("find", "wait failed for ", spawn_argv[0]);
        return -1;
    }
    if (status != 0) {
        tool_write_error("find", "command failed: ", spawn_argv[0]);
        return -1;
    }
    return 0;
}

static int evaluate_node(
    int node_index,
    const char *path,
    const PlatformDirEntry *entry,
    const FindOptions *options,
    long long now,
    FindEvalState *state
) {
    const FindNode *node = &options->nodes[node_index];

    if (state->error) {
        return 0;
    }

    switch (node->type) {
        case FIND_NODE_TRUE:
            return 1;
        case FIND_NODE_AND: {
            int left_value = evaluate_node(node->left, path, entry, options, now, state);
            if (!left_value || state->error) {
                return 0;
            }
            return evaluate_node(node->right, path, entry, options, now, state);
        }
        case FIND_NODE_OR: {
            int left_value = evaluate_node(node->left, path, entry, options, now, state);
            if (left_value || state->error) {
                return left_value;
            }
            return evaluate_node(node->right, path, entry, options, now, state);
        }
        case FIND_NODE_NOT:
            return !evaluate_node(node->left, path, entry, options, now, state);
        case FIND_NODE_NAME:
            return tool_wildcard_match(node->text, tool_base_name(path));
        case FIND_NODE_INAME:
            return wildcard_match_casefold(node->text, tool_base_name(path));
        case FIND_NODE_PATH:
            return tool_wildcard_match(node->text, path);
        case FIND_NODE_TYPE:
            return matches_type_filter(entry, node->type_filter);
        case FIND_NODE_MTIME: {
            unsigned long long age_days = 0ULL;
            if (now > entry->mtime) {
                age_days = (unsigned long long)((now - entry->mtime) / 86400);
            }
            return matches_numeric_filter(age_days, node->relation, node->value);
        }
        case FIND_NODE_NEWER:
            return entry->mtime > (long long)node->value;
        case FIND_NODE_SIZE:
            return matches_numeric_filter(entry->size, node->relation, node->value);
        case FIND_NODE_PERM:
            return matches_perm_filter(entry->mode, node->relation, node->value);
        case FIND_NODE_USER:
            return entry->uid == (unsigned int)node->value;
        case FIND_NODE_GROUP:
            return entry->gid == (unsigned int)node->value;
        case FIND_NODE_EMPTY:
            return matches_empty_filter(path, entry);
        case FIND_NODE_PRINT:
            if (state->allow_action && tool_write_record_text(1, path, 0) != 0) {
                state->error = 1;
            }
            return 1;
        case FIND_NODE_PRINT0:
            if (state->allow_action && tool_write_record_text(1, path, 1) != 0) {
                state->error = 1;
            }
            return 1;
        case FIND_NODE_PRUNE:
            if (entry->is_dir) {
                state->prune = 1;
            }
            return 1;
        case FIND_NODE_EXEC:
            if (state->allow_action && run_exec_action(path, options, node) != 0) {
                state->error = 1;
                return 0;
            }
            return 1;
        default:
            return 0;
    }
}

static int parse_expression(FindParser *parser, int *node_out);

static int parse_primary(FindParser *parser, int *node_out) {
    const char *token;
    int node_index;

    if (parser->index >= parser->argc) {
        rt_write_line(2, "find: missing expression");
        return -1;
    }

    token = parser->argv[parser->index];
    if (rt_strcmp(token, "!") == 0 || rt_strcmp(token, "-not") == 0) {
        parser->index += 1;
        if (parse_primary(parser, node_out) != 0) {
            return -1;
        }
        node_index = add_node(parser->options, FIND_NODE_NOT);
        if (node_index < 0) {
            rt_write_line(2, "find: expression too large");
            return -1;
        }
        parser->options->nodes[node_index].left = *node_out;
        *node_out = node_index;
        return 0;
    }

    if (rt_strcmp(token, "(") == 0) {
        parser->index += 1;
        if (parse_expression(parser, node_out) != 0) {
            return -1;
        }
        if (parser->index >= parser->argc || rt_strcmp(parser->argv[parser->index], ")") != 0) {
            rt_write_line(2, "find: missing ')'");
            return -1;
        }
        parser->index += 1;
        return 0;
    }

    if (rt_strcmp(token, "-name") == 0 || rt_strcmp(token, "-iname") == 0 || rt_strcmp(token, "-path") == 0 ||
        rt_strcmp(token, "-type") == 0 || rt_strcmp(token, "-mtime") == 0 || rt_strcmp(token, "-size") == 0 ||
        rt_strcmp(token, "-newer") == 0 || rt_strcmp(token, "-perm") == 0 || rt_strcmp(token, "-user") == 0 || rt_strcmp(token, "-group") == 0 ||
        rt_strcmp(token, "-mindepth") == 0 || rt_strcmp(token, "-maxdepth") == 0) {
        if (parser->index + 1 >= parser->argc) {
            rt_write_line(2, "find: missing argument");
            return -1;
        }
    }

    if (rt_strcmp(token, "-name") == 0) {
        node_index = add_node(parser->options, FIND_NODE_NAME);
        parser->options->nodes[node_index].text = parser->argv[parser->index + 1];
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-iname") == 0) {
        node_index = add_node(parser->options, FIND_NODE_INAME);
        parser->options->nodes[node_index].text = parser->argv[parser->index + 1];
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-path") == 0) {
        node_index = add_node(parser->options, FIND_NODE_PATH);
        parser->options->nodes[node_index].text = parser->argv[parser->index + 1];
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-type") == 0) {
        char type_filter = parser->argv[parser->index + 1][0];
        if ((type_filter != 'b' && type_filter != 'c' && type_filter != 'd' && type_filter != 'f' && type_filter != 'l' && type_filter != 'p' && type_filter != 's') ||
            parser->argv[parser->index + 1][1] != '\0') {
            rt_write_line(2, "find: unsupported -type value");
            return -1;
        }
        node_index = add_node(parser->options, FIND_NODE_TYPE);
        parser->options->nodes[node_index].type_filter = type_filter;
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-mtime") == 0) {
        node_index = add_node(parser->options, FIND_NODE_MTIME);
        if (parse_mtime_filter(
                parser->argv[parser->index + 1],
                &parser->options->nodes[node_index].relation,
                &parser->options->nodes[node_index].value
            ) != 0) {
            rt_write_line(2, "find: invalid -mtime value");
            return -1;
        }
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-newer") == 0) {
        PlatformDirEntry reference;
        if (platform_get_path_info(parser->argv[parser->index + 1], &reference) != 0) {
            rt_write_line(2, "find: cannot stat -newer reference");
            return -1;
        }
        node_index = add_node(parser->options, FIND_NODE_NEWER);
        parser->options->nodes[node_index].value = (unsigned long long)reference.mtime;
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-size") == 0) {
        node_index = add_node(parser->options, FIND_NODE_SIZE);
        if (parse_size_filter(
                parser->argv[parser->index + 1],
                &parser->options->nodes[node_index].relation,
                &parser->options->nodes[node_index].value
            ) != 0) {
            rt_write_line(2, "find: invalid -size value");
            return -1;
        }
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-perm") == 0) {
        node_index = add_node(parser->options, FIND_NODE_PERM);
        if (parse_perm_filter(parser->argv[parser->index + 1], &parser->options->nodes[node_index].relation, &parser->options->nodes[node_index].value) != 0) {
            rt_write_line(2, "find: invalid -perm value");
            return -1;
        }
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-user") == 0) {
        unsigned int uid = 0U;
        if (tool_resolve_user_id(parser->argv[parser->index + 1], &uid) != 0) {
            rt_write_line(2, "find: unknown user");
            return -1;
        }
        node_index = add_node(parser->options, FIND_NODE_USER);
        parser->options->nodes[node_index].value = uid;
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-group") == 0) {
        unsigned int gid = 0U;
        if (tool_resolve_group_id(parser->argv[parser->index + 1], &gid) != 0) {
            rt_write_line(2, "find: unknown group");
            return -1;
        }
        node_index = add_node(parser->options, FIND_NODE_GROUP);
        parser->options->nodes[node_index].value = gid;
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-empty") == 0) {
        node_index = add_node(parser->options, FIND_NODE_EMPTY);
        parser->index += 1;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-mindepth") == 0) {
        long long depth = 0;
        if (tool_parse_int_arg(parser->argv[parser->index + 1], &depth, "find", "mindepth") != 0 || depth < 0) {
            return -1;
        }
        parser->options->has_mindepth = 1;
        parser->options->mindepth = (int)depth;
        node_index = add_node(parser->options, FIND_NODE_TRUE);
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-maxdepth") == 0) {
        long long depth = 0;
        if (tool_parse_int_arg(parser->argv[parser->index + 1], &depth, "find", "maxdepth") != 0 || depth < 0) {
            return -1;
        }
        parser->options->has_maxdepth = 1;
        parser->options->maxdepth = (int)depth;
        node_index = add_node(parser->options, FIND_NODE_TRUE);
        parser->index += 2;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-print") == 0) {
        parser->options->has_output_action = 1;
        node_index = add_node(parser->options, FIND_NODE_PRINT);
        parser->index += 1;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-print0") == 0) {
        parser->options->has_output_action = 1;
        node_index = add_node(parser->options, FIND_NODE_PRINT0);
        parser->index += 1;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-prune") == 0) {
        node_index = add_node(parser->options, FIND_NODE_PRUNE);
        parser->index += 1;
        *node_out = node_index;
        return 0;
    }
    if (rt_strcmp(token, "-exec") == 0) {
        int exec_count = 0;
        int exec_start = parser->options->exec_storage_count;

        parser->index += 1;
        while (parser->index < parser->argc && exec_count < FIND_MAX_EXEC_ARGS) {
            const char *arg = parser->argv[parser->index++];
            if (rt_strcmp(arg, ";") == 0 || rt_strcmp(arg, "+") == 0) {
                break;
            }
            if (parser->options->exec_storage_count >= FIND_MAX_EXEC_STORAGE) {
                rt_write_line(2, "find: too many -exec arguments");
                return -1;
            }
            parser->options->exec_storage[parser->options->exec_storage_count++] = arg;
            exec_count += 1;
        }

        if (exec_count == 0 || parser->index > parser->argc ||
            (parser->index > 0 &&
             rt_strcmp(parser->argv[parser->index - 1], ";") != 0 &&
             rt_strcmp(parser->argv[parser->index - 1], "+") != 0)) {
            rt_write_line(2, "find: -exec requires a command terminated by ';' or '+'");
            return -1;
        }

        parser->options->has_output_action = 1;
        node_index = add_node(parser->options, FIND_NODE_EXEC);
        parser->options->nodes[node_index].exec_start = exec_start;
        parser->options->nodes[node_index].exec_count = exec_count;
        *node_out = node_index;
        return 0;
    }

    rt_write_cstr(2, "find: unknown predicate ");
    rt_write_line(2, token);
    return -1;
}

static int parse_and_expression(FindParser *parser, int *node_out) {
    int left = -1;

    if (parse_primary(parser, &left) != 0) {
        return -1;
    }

    while (parser->index < parser->argc) {
        const char *token = parser->argv[parser->index];
        int right;
        int node_index;

        if (rt_strcmp(token, ")") == 0 || rt_strcmp(token, "-o") == 0 || rt_strcmp(token, "-or") == 0) {
            break;
        }
        if (rt_strcmp(token, "-a") == 0 || rt_strcmp(token, "-and") == 0) {
            parser->index += 1;
        } else if (!is_primary_token(token)) {
            break;
        }

        if (parse_primary(parser, &right) != 0) {
            return -1;
        }

        node_index = add_node(parser->options, FIND_NODE_AND);
        if (node_index < 0) {
            rt_write_line(2, "find: expression too large");
            return -1;
        }
        parser->options->nodes[node_index].left = left;
        parser->options->nodes[node_index].right = right;
        left = node_index;
    }

    *node_out = left;
    return 0;
}

static int parse_expression(FindParser *parser, int *node_out) {
    int left = -1;

    if (parse_and_expression(parser, &left) != 0) {
        return -1;
    }

    while (parser->index < parser->argc) {
        const char *token = parser->argv[parser->index];
        int right;
        int node_index;

        if (rt_strcmp(token, "-o") != 0 && rt_strcmp(token, "-or") != 0) {
            break;
        }
        parser->index += 1;

        if (parse_and_expression(parser, &right) != 0) {
            return -1;
        }

        node_index = add_node(parser->options, FIND_NODE_OR);
        if (node_index < 0) {
            rt_write_line(2, "find: expression too large");
            return -1;
        }
        parser->options->nodes[node_index].left = left;
        parser->options->nodes[node_index].right = right;
        left = node_index;
    }

    *node_out = left;
    return 0;
}

static int needs_only_type(const FindOptions *options) {
    for (int i = 0; i < options->node_count; ++i) {
        switch (options->nodes[i].type) {
            case FIND_NODE_TRUE: case FIND_NODE_AND: case FIND_NODE_OR: case FIND_NODE_NOT:
            case FIND_NODE_NAME: case FIND_NODE_INAME: case FIND_NODE_PATH: case FIND_NODE_TYPE:
            case FIND_NODE_PRINT: case FIND_NODE_PRINT0: case FIND_NODE_PRUNE:
                break;
            default:
                return 0;
        }
    }
    return 1;
}

static int find_walk_callback(const char *path, const PlatformDirEntry *entry, int depth, ToolWalkControl *control, void *user_data) {
    FindWalkContext *context = (FindWalkContext *)user_data;
    const FindOptions *options = context->options;
    FindEvalState state;

    state.allow_action = (!options->has_mindepth || depth >= options->mindepth) &&
                         (!options->has_maxdepth || depth <= options->maxdepth);
    state.prune = 0;
    state.error = 0;

    if (evaluate_node(options->root_node, path, entry, options, context->now, &state) &&
        !options->has_output_action && state.allow_action) {
        if (context->output ? (tool_output_buffer_write_cstr(context->output, path) ||
                               tool_output_buffer_write_char(context->output, '\n'))
                            : tool_write_record_text(1, path, 0)) {
            context->write_failed = 1;
            return -1;
        }
    }
    if (state.error) {
        return -1;
    }
    control->prune = state.prune;
    return 0;
}

int main(int argc, char **argv) {
    const char *start_paths[FIND_MAX_START_PATHS];
    int start_count = 0;
    FindOptions options;
    FindParser parser;
    FindWalkContext walk_context = {0};
    static ToolOutputBuffer output;
    ToolWalkOptions walk_options;
    long long now;
    int i;

    rt_memset(&options, 0, sizeof(options));
    options.root_node = -1;

    i = 1;
    while (i < argc && !is_primary_token(argv[i])) {
        if (start_count >= FIND_MAX_START_PATHS) {
            rt_write_line(2, "find: too many start paths");
            return 1;
        }
        start_paths[start_count++] = argv[i];
        i += 1;
    }

    if (i < argc) {
        parser.argc = argc;
        parser.argv = argv;
        parser.index = i;
        parser.options = &options;

        if (parse_expression(&parser, &options.root_node) != 0) {
            print_usage();
            return 1;
        }
        if (parser.index != argc) {
            print_usage();
            return 1;
        }
    }

    if (start_count == 0) {
        start_paths[start_count++] = ".";
    }
    if (options.root_node < 0) {
        options.root_node = add_node(&options, FIND_NODE_TRUE);
    }

    now = platform_get_epoch_time();
    walk_context.options = &options;
    walk_context.now = now;
    if (!options.has_output_action && !platform_isatty(1)) {
        walk_context.output = &output;
        tool_output_buffer_init(&output, 1);
    }
    walk_options.min_depth = 0;
    walk_options.max_depth = options.has_maxdepth ? options.maxdepth : -1;
    walk_options.type_only = needs_only_type(&options);
    for (i = 0; i < start_count; ++i) {
        int rc = tool_walk_path(start_paths[i], &walk_options, find_walk_callback, &walk_context);
        if (walk_context.write_failed || (walk_context.output && tool_output_buffer_flush(&output))) {
            tool_write_error("find", "write error", 0);
            return 1;
        }
        if (rc != 0) {
            rt_write_cstr(2, "find: cannot access ");
            rt_write_line(2, start_paths[i]);
            return 1;
        }
    }
    return 0;
}

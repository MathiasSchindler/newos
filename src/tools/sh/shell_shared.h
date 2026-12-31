#ifndef NEWOS_SHELL_SHARED_H
#define NEWOS_SHELL_SHARED_H

#include "platform.h"
#include "runtime.h"
#include "tool_util.h"

#define SH_MAX_LINE 4096
#define SH_MAX_DEPTH 64
#define SH_HEREDOC_PREFIX "/tmp/newos-sh-heredoc-"

typedef struct ShWord ShWord;
typedef struct ShNode ShNode;
typedef struct {
    RtArena arena;
    unsigned int refs;
    ShNode *root;
} ShProgram;

enum { SH_WORD, SH_IN, SH_OUT, SH_APPEND, SH_DUP, SH_HERE };
struct ShWord {
    ShWord *next, *next_doc;
    char *text, *here;
    int type, fd;
};

enum { SH_SIMPLE, SH_BRACE, SH_SUB, SH_DEFINE, SH_IF, SH_WHILE, SH_FOR, SH_CASE };
enum { SH_ALWAYS, SH_AND, SH_OR, SH_BACKGROUND };
struct ShNode {
    ShNode *next, *pipe, *body, *condition, *other;
    ShWord *words;
    char *name;
    ShProgram *owner;
    int type, link, negate;
};

typedef struct {
    char **argv;
    int argc;
    size_t capacity;
} ShCommand;

typedef struct {
    int active, job_id, pid_count;
    int *pids, *statuses;
    char *command;
} ShJob;

typedef struct { char *name, *value; } ShAlias;
typedef struct { char *name; ShNode *body; } ShFunction;
typedef struct ShVar {
    struct ShVar *next;
    char *name, *value;
    int exported;
} ShVar;

enum { SH_NORMAL, SH_RETURN, SH_BREAK, SH_CONTINUE };
enum { SH_FIELDS, SH_SCALAR, SH_PATTERN, SH_DOCUMENT };
extern int shell_should_exit, shell_exit_status, shell_last_status;
extern int sh_interactive, sh_errexit, sh_nounset, sh_flow, sh_loops, sh_calls, sh_tested, sh_last_pid, sh_pid;
extern char shell_tool_dir[SH_MAX_LINE];
extern char **shell_history;
extern size_t shell_history_count;
extern ShJob *shell_jobs;
extern size_t shell_jobs_count;
extern ShAlias *shell_aliases;
extern size_t shell_alias_count;
extern ShFunction *shell_functions;
extern size_t shell_function_count;
extern ShCommand sh_positional;
extern const char *sh_zero;

char *sh_copy(const char *s, size_t n);
int sh_arg(ShCommand *cmd, const char *s);
void sh_free_args(ShCommand *cmd);
int sh_set_shell_positionals_from_argv(int argc, char *const *argv, int start);
int sh_shift_shell_positionals(unsigned int count);
int sh_contains_slash(const char *text);
int sh_is_name_start_char(char ch);
int sh_is_name_char(char ch);
void sh_add_history_entry(const char *line);
const char *sh_lookup_shell_alias(const char *name);
int sh_set_shell_alias(const char *assignment);
ShNode *sh_lookup_shell_function(const char *name);
int sh_define(ShNode *node);
const char *sh_value(const char *name);
int sh_assign(const char *name, const char *value, int exported);
int sh_exported(const char *name);
int sh_apply_environment(void);
int sh_unset(const char *name);
int sh_resolve_shell_command_path(const char *name, char *buffer, size_t buffer_size);
int sh_read_line_from_fd(int fd, char *buffer, size_t buffer_size, int *eof_out);
int sh_line_ends_with_continuation(const char *line);
int sh_append_continuation_line(char *line, size_t line_size, const char *next_line);
int sh_shell_is_interactive(int fd);
int sh_process_interactive_stream(int (*run_line_fn)(char *line));

const char *sh_balanced(const char *open, unsigned int depth);
int sh_parse(ShProgram *program, const char *text);
void sh_release(ShProgram *program);
int sh_run_text(const char *text);
int sh_source(const char *path);
int sh_call(ShNode *body, const ShCommand *cmd);
int sh_run_list(ShNode *node);
int sh_expand(ShCommand *cmd, const char *text, int mode);
int sh_match(const char *pattern, const char *text);
int sh_directory(const char *dir, int hidden, PlatformLightDirEntry **entries, size_t *count);
int sh_capture(const char *text, ToolByteBuffer *buf);
int sh_builtin(ShCommand *cmd, ToolBuiltin id, int output_fd);
ToolBuiltin sh_resolve_builtin(const ShCommand *cmd);
int sh_options(const char *flags, int invocation);
ShJob *sh_find_job_by_id(int job_id);
int sh_wait_job(ShJob *job);
void sh_poll_jobs(void);
void sh_run_traps(int exiting);
void sh_reset_traps(void);

#endif

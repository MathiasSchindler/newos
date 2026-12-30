# SHELL

## NAME

shell - the `sh` command and its internal shell subsystem

## DESCRIPTION

The shell component consists of the `sh` tool plus a private subsystem in
`src/tools/sh/`. It provides an interactive command shell and script runner for
the repository userland, but it is still intentionally smaller than a full
production shell such as `bash`.

## CURRENT CAPABILITIES

- pipelines, redirections, semicolon-separated commands, and `&&`/`||`
- background jobs with `jobs`, `fg`, `bg`, and `wait`
- variable assignment and expansion, wildcard expansion, and command
  substitution with `$()`
- `if`, `while`, `for`, `case`, and shell-function definitions
- here-documents and aliases
- interactive history plus simple line editing and completion when run on a TTY

## INTERNAL LAYOUT

The public entry point remains `src/tools/sh.c`. Private shell implementation
files live under `src/tools/sh/`:

- `shell_parser.c` — tokenization and parse-tree construction
- `shell_expand.c` — quote-aware field expansion, pattern matching and arithmetic
- `shell_execution.c` — process launching, pipelines, and job handling
- `shell_builtins.c` — built-in commands and shell state updates
- `shell_interactive.c` — line editing, prompt loop, and command history
- `shell_shared.h` — shared line-size constants and data structures

## CURRENT BOUNDARIES

- The subsystem is private to `sh`; other tools should not depend on it
- Interactive features only apply when the shell is attached to a terminal
- Pipelines, command arguments, jobs, history, aliases, and functions use
  growable storage rather than small fixed entry counts; allocation failures
  are reported as shell errors or leave optional state such as history unchanged
- Named scripts are read in blocks and parsed before execution. Functions
  retain their defining parse arena and save/restore positional arguments.
  Words are expanded only when the selected command runs, including on
  each loop iteration. Standard input is read without consuming data that
  a command might read; the interactive editor retains a fixed line limit.
- External commands, pipeline stages, background groups and command
  substitutions use the platform process and descriptor APIs. Foreground
  builtins run in the parent, with redirections restored afterwards. `echo`,
  `test` and `[` share their implementations with the standalone commands.
- The Windows backend does not yet implement native shell process creation,
  descriptor replacement, stack limits or signal handlers.
- No process substitution, and shell-language compatibility is still narrower
  than `bash` or `dash`

## SEE ALSO

man, sh, project-layout, runtime

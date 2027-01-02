# SH

## NAME

sh - command shell for the newos userland

## SYNOPSIS

```
sh [-eiu]
sh [-eu] -c COMMAND [NAME [ARG ...]]
sh [-eu] [--] SCRIPT [ARG ...]
```

## DESCRIPTION

`sh` provides the project's interactive and scriptable shell environment. With
no arguments it reads commands from standard input, using interactive mode when
stdin is a terminal. With `-c` it executes a single command string, and with a
script path it runs the file non-interactively.

## CURRENT CAPABILITIES

- interactive command entry with in-session history, cursor movement, and basic
  line editing conveniences
- one-shot execution with `-c` and script execution from a file
- comments, shebangs, multiline functions, `return` and sourcing with `. FILE [ARG ...]`
- `if`/`elif`/`else`, `case`, `for`, `while`, `break`, `continue`, `&&`,
  `||`, `!`, `{ ...; }` groups and `( ... )` subshells
- pipelines, `<`, `>`, `>>`, `2>`, descriptor duplication such as `2>&1`,
  and here-documents. A quoted delimiter such as `<<'EOF'` preserves literal
  input; an unquoted delimiter permits expansion
- `NAME=value` shell variables, `export`, `unset`, temporary command
  assignments, `IFS` field splitting, filename expansion and aliases
- defaults and alternatives (`${x:-word}`, `${x:+word}`, `${x:=word}`),
  byte lengths (`${#x}`), prefix/suffix removal (`#`, `##`, `%`, `%%`),
  integer arithmetic `$((...))`, and command substitution `$(...)`
- builtins `:`, `true`, `false`, `echo`, `printf`, `test`, `[`, `cd`, `exit`, `exec`,
  `pwd`, `dirname`, `basename`, `read`, plain `cat`, `cmp -s`, `mkdir`, `wc`,
  `history`, `set`, `shift`, `alias` and `command -v`
- background jobs with `&`, `$!`, `jobs`, `fg`, `bg`, `wait [PID ...]`,
  and `trap ACTION EXIT` or `trap ACTION SIGNAL ...`
- script and `-c` argument visibility through `$0`, `$1` ... `${10}`, `$#`,
  `$*`, and `$@`
- interactive Tab completion for command names and path arguments

## OPTIONS

- `-c COMMAND` — execute `COMMAND` and exit. The next argument sets `$0`.
- `-e` — stop on an unhandled command failure. Conditions and commands
  tested by `!`, `&&` or `||` can handle nonzero statuses.
- `-u` — report unbound parameters instead of substituting an empty string.
- `-i` — request interactive mode.
- `SCRIPT [ARG ...]` — read commands from `SCRIPT`; extra command-line
  arguments are exposed through the usual positional-parameter expansions

## SCRIPT BEHAVIOR

`set -eu` enables both checks; `set +e` and `set +u` disable them.
`set -- ARG ...` replaces the positional parameters. Quoted `"$@"` keeps
each argument separate, including empty arguments. `$(...)` strips trailing
newlines, not spaces. Expanded values are not re-parsed as shell syntax.

`wait PID` returns the saved status of the background job identified by
`$!`. `wait` without arguments waits for all outstanding jobs. `wait -n`
returns the status of one completed background job, waiting if needed, or
127 if none remain. `wait -n -p NAME` also stores its last pipeline PID
in NAME. Other jobs retain their statuses for subsequent waits.

`read [-r] [NAME ...]` reads one line from standard input without consuming
the next one. It splits on `IFS`, assigning the remainder to the last name.
Use `IFS= read -r line` to preserve spaces and backslashes, or omit the
names to use `REPLY`. EOF before a newline returns a nonzero status.

Small here-documents (up to 512 bytes after expansion) use a pipe. Larger
ones use a temporary file so the shell cannot block filling an unread pipe.
Plain `cat`, `cmp -s FILE1 FILE2`, `mkdir [-p] [--] DIR ...`, and
`wc -c [FILE]` or `wc -l [FILE]` run in the shell. Other forms, including
`mkdir -m`, `wc -w`, combined count options and multiple input files,
use the external executable. Explicit paths always run the specified
executable. For repeated commands, a script or loop in one shell avoids
launching a new shell for each operation. Pipeline stages and background
jobs still run in child processes.

`exec [--] PROGRAM [ARG ...]` replaces the current shell with an external
program. A successful replacement does not run the shell's `EXIT` trap.
In a pipeline or background job only the child is replaced. A failed
program lookup exits a noninteractive shell with status 127; a failed
execution after lookup returns 126. With no program, `exec` keeps the
redirections for subsequent commands, for example `exec >log`.

Signal actions run between commands, not inside the signal handler. `trap - SIGNAL`
restores the default disposition. `ulimit -s` prints the soft stack limit
in KiB or `unlimited`; `ulimit -s N` changes it for this shell and future
children, subject to the system hard limit.

## INTERACTIVE CONVENIENCES

- `Tab` completes command names and path fragments in interactive mode
- the interactive prompt shows the current working directory by default
- `Up` / `Down` browse the current session history
- `Left` / `Right`, `Home`, and `End` move the cursor within the line
- `Ctrl-A`, `Ctrl-E`, `Ctrl-U`, `Ctrl-K`, `Ctrl-W`, and `Backspace` provide
  quick line editing
- if raw terminal mode is unavailable, common control-key edits and unique Tab
  completions are still replayed sensibly from scripted tty input

## LIMITATIONS

- it is not a full drop-in replacement for a mature POSIX shell
- job control and interactive convenience features remain basic compared with `bash` or `dash`
- named scripts are read and parsed in memory; interactive editing still
  uses a 4,096-byte buffer. Nesting and call depth are bounded at 64.
- filename expansion handles the final path component. Arithmetic supports
  decimal integers, basic arithmetic and comparisons, not the full POSIX
  arithmetic language. Redirections are limited to descriptors 0-2.
- subshells, pipelines, signal traps and resource limits require native
  platform support; the Windows no-CRT backend lacks these primitives.
- positional parameter handling is intentionally compact and does not yet match every quoting edge case of a full POSIX shell
- shell invocation options are intentionally minimal; login-shell startup, rc-file loading, and broader compatibility modes are not implemented yet

## EXAMPLES

```
sh
sh -c 'echo hello | wc -c'
sh build-script.sh
sh -c 'echo "$0 -> $1"' name value
sh -eu -c 'for path in "$@"; do echo "${path%.c}"; done' sh one.c two.c
sh -c '(exit 7) & pid=$!; wait "$pid"; echo "$?"'
sh -c 'ulimit -s'
printf 'echo hello\n' | sh
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

man, shell, env, test

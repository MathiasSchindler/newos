# STAT

## NAME

stat - display file or file-system status

## SYNOPSIS

```
stat [-L] [-f] [-c FORMAT] PATH ...
```

## DESCRIPTION

`stat` displays metadata about each PATH: size, permissions, timestamps,
inode number, and link count. With `-f` it reports file-system statistics
instead of file metadata.

## CURRENT CAPABILITIES

- File metadata: name, size, blocks, type, mode, links, uid/gid, timestamps
- File-system metadata with `-f`: type, block size, total/free/available blocks
- Follow symlinks with `-L`
- Custom format string with `-c` (or `--format`/`--printf`)
- Format specifiers for file mode: `%n` (name), `%s` (size), `%b` (allocated 512-byte blocks),
  `%B` (block size), `%f` (hex mode), `%F` (type string), `%i` (inode),
  `%h` (links), `%u`/`%g` (uid/gid), `%U`/`%G` (user/group names),
  `%a` (octal perms), `%A` (permission string), `%x`/`%y`/`%z` (timestamps),
  `%X`/`%Y`/`%Z` (epoch seconds), `%W` (birth time), `%t`/`%T` (device)

## OPTIONS

- `-L`, `--dereference` — follow symlinks (stat the target, not the link)
- `-f`, `--file-system` — display file-system status instead of file status
- `-c FORMAT`, `--format=FORMAT` — use FORMAT instead of default output;
  appends newline after each path
- `--printf=FORMAT` — like `--format` but does not append a newline; escape
  sequences in FORMAT are interpreted

## LIMITATIONS

- The default (non-format) output layout may differ from GNU `stat`.
- No `--terse` mode.
- format escapes cover the documented subset and do not include every GNU/BSD
  `%` sequence.
- birth time, file flags, ACLs, xattrs, and security labels are not exposed.

## EXAMPLES

```
stat file.txt
stat -L /proc/self
stat -f /home
stat -c "%n: %s bytes" *.c
stat --printf="%Y\n" file.txt
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

ls, file, du

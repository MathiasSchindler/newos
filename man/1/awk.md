# AWK

## NAME

awk - pattern-action text processing language

## SYNOPSIS

```
awk [-F sep] [-v var=value] [-f program-file]... ['program'] [file ...]
```

## DESCRIPTION

`awk` reads input records, splits them into fields, and executes pattern-action
rules. This implementation focuses on a practical, low-dependency subset that
covers common field-processing tasks without pulling in a heavyweight runtime.

## CURRENT CAPABILITIES

- `BEGIN` and `END` blocks
- Regex pattern matching with `/regex/`, `expr ~ /regex/`, and `expr !~ /regex/`
- Record and field access via `$0`, `$1` ... `$NF`
- Built-in variables: `FS`, `OFS`, `RS`, `ORS`, `NR`, `FNR`, `NF`, `FILENAME`,
  `ARGC`
- Simple variable assignment in the program and via `-v var=value`
- `print` and `printf` with `%%`, `%s`, `%c`, `%d`, `%i`, `%u`, `%o`, `%x`,
  `%X`, width, precision, left alignment, and zero padding
- Inline programs or one/more `-f` program files

Separate statements with newlines or semicolons. A pattern without an action
prints the matching record; an explicit `{}` does nothing. A program containing
only `BEGIN` actions exits without opening input files or waiting for stdin.
`END` can access the last record and its fields, including `$NF`.

The default `FS` splits on runs of Unicode whitespace. A single non-space
separator such as `.` or `|` is literal. Longer separators use regular
expressions; only nonempty matches separate fields. Changing `FS` takes
effect on the next record, not on fields already read.

Record storage and the field index grow as needed. Long records and variable
values are not clipped to fixed buffers. Input is text; embedded NUL bytes
produce an error. Invalid formats, missing format arguments, integer overflow,
and read or write errors also produce diagnostics and a nonzero exit status.

## OPTIONS

| Flag | Description |
|------|-------------|
| `-F sep` | Set `FS` before executing `BEGIN` blocks. Common escapes like `\t` are accepted. |
| `-v var=value` | Predefine a variable or separator setting before execution. |
| `-f program-file` | Read program text from `program-file`. May be used more than once. |

## LIMITATIONS

- This is still a focused awk subset rather than full POSIX/GNU awk.
- No user-defined functions, range patterns, `ARGV`, or the full awk expression/control-flow language are implemented.
- `RS` is treated as a literal record separator string rather than full awk regex/paragraph-mode semantics.
- The program must fit in 32 KiB including its terminator. Limits are 16
  clauses, 16 statements per clause, 16 expressions per statement, 64 user
  variables, and 1,023 bytes per identifier.
- `NR` and `FNR` can be set to nonnegative integers. Assignments to `NF`,
  `FILENAME`, and `ARGC` are not supported.
- Integer `printf` conversions truncate decimal fractions toward zero.
  Floating-point formats and general arithmetic are not supported.
- No `OFMT`/`CONVFMT`, locale-aware formatting, or advanced `getline` forms.

## EXAMPLES

```
awk '{ print $1 }' file.txt
awk '{ print $1, $NF }' file.txt
awk -F: '{ print $1 }' /etc/passwd
awk -v prefix=tag 'FNR == 1 { print FILENAME } { print prefix, $1 }' \
  file1 file2
awk 'BEGIN { print ARGC }' file1 file2
awk -f script.awk input.txt
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

sed, grep, tr

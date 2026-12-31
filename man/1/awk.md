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
- Record and field access via `$0`, `$1` ... `$NF`, `$i` and `$(expression)`
- Built-in variables: `FS`, `OFS`, `RS`, `ORS`, `NR`, `FNR`, `NF`, `FILENAME`,
  `ARGC`
- Scalar variables, `-v var=value`, assignment statements, `+=`, `-=`,
  `*=`, `/=`, `%=`, and prefix or postfix `++` and `--` on user variables
- Decimal numbers and exponents, parentheses, `+`, `-`, `*`, `/`, `%`,
  comparisons, short-circuit `&&` and `||`, `!`, `?:`, and string
  concatenation by juxtaposition
- `if`/`else`, `for`, `while`, `break`, `continue`, `next`, and `exit`
  with an optional status from 0 to 255. `exit` still runs `END` rules.
- `length()` counts UTF-8 code points in the record or an argument;
  `int(x)` truncates toward zero.
- `print` and `printf` with `%%`, `%s`, `%c`, `%d`, `%i`, `%u`, `%o`, `%x`,
  `%X`, `%f`, `%e`, `%g` and uppercase variants. Width and precision can
  be literals or `*`. Numeric flags include `-`, `+`, space, `#` and `0`.
  Literal formats are prepared once; `*` arguments and dynamic format
  strings are evaluated each time the statement runs. Numeric self-updates
  such as `i=i+1` check the current type on each iteration, including after
  the loop body has reassigned the variable.
- Inline programs or one/more `-f` program files

Separate statements with newlines or semicolons. `#` starts a comment outside
strings and regular expressions. A pattern without an action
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
- No arrays, user-defined functions, range patterns, `ARGV`, field
  assignment, output redirection, or full POSIX expression language.
- `RS` is treated as a literal record separator string rather than full awk regex/paragraph-mode semantics.
- The program must fit in 32 KiB including its terminator. The parsed program
  uses growable storage with a nesting limit of 64, up to 64 user variables
  and up to 1,023 bytes per identifier.
- `NR` and `FNR` can be set to nonnegative integers. Assignments to `NF`,
  `FILENAME`, and `ARGC` are not supported.
- Arithmetic uses binary64. `print` uses six significant digits for
  non-integral results. Integer `printf` conversions truncate fractions
  toward zero and preserve 64-bit decimal integer fields without a
  floating-point round trip. `%c` writes one byte. Floating precision
  is limited to 1,024 places.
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
awk 'BEGIN { for (i = 1; i <= 10; ++i) printf "%05d\n", i }'
awk '$1 == "keep" { total += $2; n++ } END { if (n) print total / n }' data
awk '{ for (i = 1; i <= NF; i++) print i ":" $i }' data
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

sed, grep, tr

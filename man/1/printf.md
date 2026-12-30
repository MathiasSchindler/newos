# PRINTF

## NAME

printf - format and print data

## SYNOPSIS

```
printf [--] FORMAT [ARG ...]
```

## DESCRIPTION

`printf` formats the ARG values according to FORMAT and writes the result to
standard output. FORMAT follows C `printf` conventions.
The newos shell provides the same formatter as a builtin. Use an explicit
path to invoke the standalone executable instead.

## CURRENT CAPABILITIES

- Conversion specifiers: `%d`, `%i`, `%u`, `%o`, `%x`, `%X`, `%f`, `%F`, `%e`,
  `%E`, `%g`, `%G`, `%s`, `%c`, `%b`, `%q`, `%%`
- Escape sequences in FORMAT: `\n`, `\t`, `\r`, `\\`, `\a`, `\b`, `\f`,
  `\v`, octal `\NNN`, hex `\xNN`
- Literal widths and precisions, or `*` to consume an integer argument.
  A negative width left-aligns the value; a negative precision is omitted.
- Flags: `-` (left-align), `+` (force sign), ` ` (space for positive),
  `0` (zero-pad), `#` (alternate form)
- FORMAT repeats until all supplied arguments are consumed. `%2$s` selects
  the second argument in each repetition. Missing numeric operands default
  to zero, and missing strings to the empty string.
- `%b` decodes escapes in the argument, including `\0NNN`. Embedded NUL
  bytes are written, not treated as string terminators. `\c` in FORMAT or
  `%b` stops the entire command successfully.
- Integer arguments accept decimal, leading-zero octal, `0x` hexadecimal
  and a leading single or double quote followed by a byte.

## OPTIONS

`--` ends option processing and is followed by FORMAT.

## EXIT STATUS

Zero on success. Invalid conversions, invalid numeric operands, unsupported
precision, overflow and write errors produce a diagnostic and return 1.

## LIMITATIONS

- `%q` uses simple POSIX shell single-quote escaping; it does not attempt locale-specific or shell-specific `$'...'` forms.
- No `-v VAR` assignment mode.
- Floating-point arguments use binary64 and a decimal point independent of
  locale. Precision is limited to 1,024 places. Rounding is to nearest,
  ties to even, for the parsed binary value. Decimal input conversion is
  not a fully correctly rounded `strtod` replacement.
- Width and string precision count bytes. There are no C length modifiers.
- Unicode escape processing is intentionally limited; shell-specific extensions
  should be handled by the caller's shell or another formatter.

## EXAMPLES

```
printf "Hello, %s!\n" world
printf "%d + %d = %d\n" 1 2 3
printf "%08x\n" 255
printf "%-10s %5d\n" item 42
printf "%b" "line1\nline2\n"
printf "%q\n" "can't stop"
printf '\317\372\355\376' > magic.bin
printf '%+08d %#x %.*f\n' 42 255 3 1.25
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

echo, awk

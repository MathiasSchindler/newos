# ECHO

## NAME

echo - write arguments to standard output

## SYNOPSIS

```
echo [-neE] [ARG ...]
```

## DESCRIPTION

`echo` prints its arguments separated by spaces and normally terminates the
output with a newline. It is intended for simple shell-friendly text output.

## CURRENT CAPABILITIES

- print arguments separated by single spaces
- terminate output with a newline unless suppressed
- preserve arguments literally by default, or interpret backslash escapes
- shell-friendly use in scripts and pipelines for simple status output

## OPTIONS

- `-n` suppresses the trailing newline.
- `-e` enables escapes including `\n`, `\t`, `\\`, `\xHH`, octal bytes
  and `\c` (stop without a newline).
- `-E` disables escape processing. The last `e` or `E` wins.

Leading options can be combined. A token containing any other option
letter, or `--`, is printed literally and ends option processing.

## LIMITATIONS

- Use `printf` when portable escape handling or exact formatting matters.

## EXAMPLES

```
echo hello
echo build complete
echo "-n is literal here"
```

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

printf, tee, sh

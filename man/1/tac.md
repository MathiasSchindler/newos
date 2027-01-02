# TAC

## NAME

tac - concatenate files in reverse

## SYNOPSIS

```
tac [-s SEP|-0] [file ...]
```

## DESCRIPTION

tac reads one or more files (or standard input) and writes their contents with the order of records reversed. By default records are newline-delimited lines.

## CURRENT CAPABILITIES

- reversing lines of files and standard input
- custom record separator via `-s`
- NUL-delimited record mode via `-0`
- processing multiple files in sequence

## OPTIONS

- `-s SEP` — use SEP as the record separator instead of newline
- `-0` — use NUL as the record separator

## LIMITATIONS

- seekable inputs are scanned backwards in blocks. Nonseekable inputs,
  such as pipes, must fit in memory. There is no fixed record count limit.
- no `-r` (treat separator as a regex) as in GNU tac
- custom separators are literal byte sequences, not locale-aware patterns

## EXAMPLES

- `tac file.txt` — print lines in reverse order
- `tac -s $'\n---\n' doc.txt` — reverse multi-line records separated by `---`
- `tac -0 nul-file` — reverse NUL-separated records

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

cat, rev, sort

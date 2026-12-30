# PASTE

## NAME

paste - merge lines of files side by side

## SYNOPSIS

```
paste [-sz] [-d DELIMS] [file ...]
```

## DESCRIPTION

paste reads corresponding records from multiple files and writes them joined by a delimiter. Shorter files supply empty fields until all inputs are exhausted. In serial mode (`-s`), each nonempty file produces one output record. A final unterminated record is included and output records are always terminated.

With no operands, paste reads standard input. Each `-` takes the next record from the same input stream, so `paste - -` pairs consecutive lines, leaving the last field empty for an odd number of lines.

## CURRENT CAPABILITIES

- parallel merge of lines from multiple files (default mode)
- serial merge of all lines from each file into one line
- configurable multi-character delimiter cycle
- NUL-terminated record mode
- reading from standard input using `-` as a filename

## OPTIONS

- `-s`, `--serial` — concatenate records within each file, skipping empty files
- `-z`, `--zero-terminated` — use NUL as the record terminator instead of newline
- `-d DELIMS`, `--delimiters=DELIMS` — cycle through UTF-8 characters (default tab), restarting for each output record. The list must not be empty. `\0` omits a separator, not a NUL byte. Other escapes include `\t`, `\n`, `\r`, `\b`, `\f`, `\v` and `\\`.

## LIMITATIONS

- parallel mode opens all named files before producing output and fails if any cannot be opened; the descriptor limit applies
- serial mode opens one file at a time and continues after an open failure, returning nonzero status

## EXAMPLES

- `paste file1 file2` — merge files side by side with a tab
- `paste -d: /etc/group /etc/passwd` — merge with colon delimiter
- `paste -s file.txt` — merge all lines into one
- `paste - - < file` — merge pairs of lines

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

join, cut, pr, column

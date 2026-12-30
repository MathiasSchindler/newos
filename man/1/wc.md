# WC

## NAME

wc - count lines, words, characters, and bytes

## SYNOPSIS

```
wc [-lwcmL] [--json] [file ...]
```

## DESCRIPTION

With no flags, `wc` prints newline, word, and byte counts. With multiple
flags it prints the selected counts in the order `-l`, `-w`, `-m`, `-c`,
`-L`, regardless of the option order. Use `-` or omit file names to read
standard input. With multiple operands, `total` sums the counts and reports
the greatest display width, not the sum of widths.

## CURRENT CAPABILITIES

- count lines, words, and bytes by default
- count UTF-8 characters with `-m`
- report maximum terminal display width with `-L`, including grapheme clusters, tabs, ANSI escapes, emoji modifiers and ZWJ sequences, and wide East Asian/emoji characters
- read from files or standard input

## OPTIONS

| Flag | Description |
|------|-------------|
| `-l`, `--lines` | Count newline bytes. An unterminated final line does not add a newline. |
| `-w`, `--words` | Count runs of non-whitespace code points using Unicode whitespace. |
| `-c`, `--bytes` | Count bytes. |
| `-m`, `--chars` | Count decoded UTF-8 code points. |
| `-L`, `--max-line-length` | Report the furthest display column reached on any line, including an unterminated final line. |
| `--json` | Write newline-delimited JSON events. |
| `-h`, `--help` | Show usage. |

Tabs advance to the next eight-column stop. Carriage return moves to column
zero and backspace moves left one column, without erasing an earlier peak.
ANSI control sequences (including CSI and OSC) contribute no display width,
but their contents still count toward lines, words, characters, and bytes.

## LIMITATIONS

- Invalid or incomplete UTF-8 is counted as one replacement character per
  invalid byte.
- No `-0` mode is implemented.
- display width (`-L`) uses compact in-tree Unicode tables, not a system locale database; set `NEWOS_AMBIGUOUS_WIDTH=2` for double-column East Asian Ambiguous characters
- rare grapheme rules and terminal-specific emoji presentation can still differ from a particular terminal
- no NUL-delimited filename input mode or locale-specific word boundary rules
  are implemented.

## EXAMPLES

```
wc file.txt
wc -l *.log
wc -m unicode.txt
wc --json file.txt
```

## JSON Output

With `--json`, `wc` writes JSON Lines using the common envelope documented in `json-output`. Each processed file or stdin target emits a `wc_result` event on stdout. The `data` object always contains all counts, even when selection flags are present:

- `file`: file path, or `null` for stdin
- `lines`: lines count
- `words`: words count
- `chars`: characters count
- `bytes`: bytes count
- `max_line_length`: maximum line length

When reading from multiple files, the accumulated counts are also written as a final `wc_result` event with `"file":"total"`. Usage warnings and errors are written to standard error as JSON diagnostic objects.

## SEE ALSO

cat, head, tail, sort

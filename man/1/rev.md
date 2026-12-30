# REV

## NAME

rev - reverse the characters in each line

## SYNOPSIS

```
rev [-0] [file ...]
```

## DESCRIPTION

`rev` reads files or standard input and reverses the grapheme clusters within
each record. A missing final terminator stays missing. Records can span
reads and are limited by available memory, not by a fixed line length.

## CURRENT CAPABILITIES

- reversing characters in each line of a file or standard input
- shared grapheme-aware reversal covering combining marks, variation selectors,
  emoji modifiers, regional-indicator flags, Hangul, and zero-width-joiner sequences
- ANSI CSI and OSC sequences are preserved as atomic spans, including OSC
  strings terminated by BEL or ESC followed by a backslash
- NUL-delimited record mode

## OPTIONS

- `-0`, `--zero-terminated` — use NUL as the record terminator instead of newline
- `--` — end options. `-` reads standard input.

## EXIT STATUS

Zero on success, one on invalid usage or an input, allocation or output
error. An output failure stops processing.

## LIMITATIONS

- no support for right-to-left text aware reversal
- rare grapheme rules outside the compact in-tree property tables are not implemented

## EXAMPLES

- `rev file.txt` — reverse each line of a file
- `echo "hello" | rev` — prints `olleh`
- `rev -0 nul-records` — reverse NUL-delimited records

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

tac, tr, cut

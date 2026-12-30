# ED

## NAME

ed - line-oriented text editor

## SYNOPSIS

```
ed [-s] [--] [file]
```

## DESCRIPTION

ed is a line-oriented text editor. It reads commands from standard input and operates on an in-memory buffer that can be loaded from and saved to a file. ed is the standard Unix editor and is useful for scripted editing.

## CURRENT CAPABILITIES

- reading a file into the buffer on startup
- navigating by line number and relative offsets (`+`, `-`)
- appending, inserting, and changing lines (`a`, `i`, `c`)
- deleting lines (`d`)
- printing lines (`p`, `n`, `l`)
- writing the buffer to a file (`w`)
- `q` warns with `?` if the buffer has unsaved changes. Repeat `q`
  immediately to discard them, use `Q` to discard without warning, or
  use `w` to save. Neither quit command writes the file.
- substitution with `s/old/new/` and `s/old/new/g`
- regex character classes, groups, alternation, quantifiers, and replacement
  back-references through the shared project regex engine
- line address ranges (`1,5p`, `.,+3d`, `%p`)
- stepped address ranges (`addr,~step`)
- global commands (`g/pattern/command`) for `p`, `n`, `d`, and `s`
- undoing the previous buffer-changing command (`u`); repeating `u` redoes
  it. A failed command or global print does not replace the saved edit.
- reading additional content into the buffer (`r`)
- `=` prints the last address of a range, or the number of lines by default

## OPTIONS

`-s` suppresses the byte counts printed by `r` and `w`. `--` ends option
processing. `--help` prints usage.

## ADDRESSES AND FILES

Lines are numbered from one. `.` is the current line, `$` the last line,
and `%` or `,` the entire buffer. Use `+` or `-` with an optional count for
relative movement. `0a` and `0r FILE` insert at the beginning. `r FILE`
without an address appends to the end of the document.

`w FILE` writes the whole buffer. `1,3w FILE` writes only lines 1 through 3.
A partial write does not mark the whole document as saved. Inserted text
for `a`, `i` and `c` ends with a line containing only `.`. An incomplete
change leaves the original lines intact. Files are text: NUL bytes are
rejected and an unterminated final line gains a newline.

## EXIT STATUS

Zero on success. Invalid commands, read or write failures and end of input
with unsaved changes return one. A confirmed discard alone is not an error.

## LIMITATIONS

- line, command and document storage grows as needed. Edits are staged in
  memory, and undo retains the displaced range. File writes are not atomic.
- global commands support the common scripted edit operations `p`, `n`, `d`,
  and `s`; nested command lists are not implemented
- full interactive diagnostics and recovery behavior are intentionally compact

## EXAMPLES

- `ed file.txt` — open file for editing
- `1,$p` — print all lines
- `3,5d` — delete lines 3 through 5
- `1,$ s/foo/bar/g` — replace all occurrences of foo with bar
- `g/^#/d` — delete all comment lines
- `u` — undo the previous buffer-changing command
- `w` — write the buffer back to disk

## JSON Output

JSON mode limitation: full structured output for this tool is not implemented yet. Until a tool-specific event schema is added, callers should treat normal stdout as the documented text or binary output and use `--json` only where the implementation accepts it for shared usage and diagnostic events. See `json-output` for the common envelope and compatibility rules.

## SEE ALSO

sed, patch, vi
